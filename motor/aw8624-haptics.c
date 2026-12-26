// SPDX-License-Identifier: GPL-2.0-only
/*
 * LibilOS: Awinic AW8624 LRA haptic driver.
 *
 * The AW8624 looks like an AW8695 without the boost converter, but registers
 * 0x31-0x3b mean different things: writing the AW8695 boost settings there
 * programs the AW8624 brake instead. This driver only plays one period of a
 * sine wave from SRAM, in a loop, at the resonant frequency of the motor.
 */
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/fixp-arith.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/regmap.h>

#define AW8624_ID			0x00
#define AW8624_CHIPID			0x24
#define AW8624_SOFT_RESET		0xaa
#define AW8624_SYSINT			0x02
#define AW8624_SYSINTM			0x03
#define AW8624_SYSCTRL			0x04
#define AW8624_SYSCTRL_WAVDAT_MASK	GENMASK(7, 6)	/* 0: 24 kHz samples */
#define AW8624_SYSCTRL_RAMINIT		BIT(5)
#define AW8624_SYSCTRL_PLAY_MASK	GENMASK(3, 2)	/* 0: from SRAM */
#define AW8624_SYSCTRL_STANDBY		BIT(0)
#define AW8624_GO			0x05
#define AW8624_WAVSEQ1			0x07
#define AW8624_WAVSEQ2			0x08
#define AW8624_WAVLOOP1			0x0f
#define AW8624_WAVLOOP1_FOREVER		0xf0
#define AW8624_BASE_ADDRH		0x21
#define AW8624_BASE_ADDRL		0x22
#define AW8624_PWMPRC			0x2d
#define AW8624_PWMDBG			0x2e
#define AW8624_PWMDBG_MODE_MASK		GENMASK(6, 5)
#define AW8624_PWMDBG_24K		(2 << 5)
#define AW8624_GAIN			0x3b
#define AW8624_GAIN_UNITY		0x80
#define AW8624_PRLVL			0x3e
#define AW8624_PROTECT_ENABLE		BIT(7)
#define AW8624_RAMADDRH			0x40
#define AW8624_RAMADDRL			0x41
#define AW8624_RAMDATA			0x42
#define AW8624_GLB_STATE		0x47
#define AW8624_GLB_STATE_MASK		GENMASK(3, 0)
#define AW8624_GLB_STATE_BRINGUP	3

#define AW8624_RAM_BASE			0x800
#define AW8624_SAMPLE_RATE		24000
/*
 * The output follows the battery: 113/128 of a full 4.4 V cell is 3.88 V peak,
 * about the 3.86 V limit that the device tree gives for this motor.
 */
#define AW8624_AMPLITUDE		113
/* Version byte plus big endian start and end address of the only waveform */
#define AW8624_RAM_HEADER		5

struct aw8624 {
	struct i2c_client *client;
	struct regmap *regmap;
	struct gpio_desc *reset;
	struct input_dev *input;
	struct work_struct work;
	u32 f0;			/* tenths of Hz */
	u16 level;
};

static const struct regmap_config aw8624_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x7f,
	.cache_type = REGCACHE_NONE,
};

static int aw8624_stop(struct aw8624 *aw)
{
	unsigned int state;
	bool asked = false;
	int err, i;

	for (i = 0; i < 100; i++) {
		err = regmap_read(aw->regmap, AW8624_GLB_STATE, &state);
		if (err)
			return err;
		state &= AW8624_GLB_STATE_MASK;
		if (!state)
			return regmap_set_bits(aw->regmap, AW8624_SYSCTRL,
					       AW8624_SYSCTRL_STANDBY);
		/* While it is starting up the chip ignores a stop request */
		if (state > AW8624_GLB_STATE_BRINGUP && !asked) {
			err = regmap_write(aw->regmap, AW8624_GO, 0);
			if (err)
				return err;
			asked = true;
		}
		usleep_range(2000, 2500);
	}
	return -ETIMEDOUT;
}

static int aw8624_start(struct aw8624 *aw)
{
	unsigned int dummy;
	int err;

	err = aw8624_stop(aw);
	if (err)
		return err;
	err = regmap_write(aw->regmap, AW8624_GAIN,
			   max(1, aw->level * AW8624_GAIN_UNITY / 0xffff));
	if (err)
		return err;
	err = regmap_clear_bits(aw->regmap, AW8624_SYSCTRL, AW8624_SYSCTRL_STANDBY);
	if (err)
		return err;
	/* Reading clears what was latched while in standby */
	err = regmap_read(aw->regmap, AW8624_SYSINT, &dummy);
	if (err)
		return err;
	return regmap_write(aw->regmap, AW8624_GO, 1);
}

static void aw8624_work(struct work_struct *work)
{
	struct aw8624 *aw = container_of(work, struct aw8624, work);
	int err = aw->level ? aw8624_start(aw) : aw8624_stop(aw);

	if (err)
		dev_err_ratelimited(&aw->client->dev, "failed to %s: %d\n",
				    aw->level ? "start" : "stop", err);
}

static int aw8624_play(struct input_dev *dev, void *data, struct ff_effect *effect)
{
	struct aw8624 *aw = input_get_drvdata(dev);

	aw->level = max(effect->u.rumble.strong_magnitude,
			effect->u.rumble.weak_magnitude);
	schedule_work(&aw->work);
	return 0;
}

static void aw8624_close(struct input_dev *dev)
{
	struct aw8624 *aw = input_get_drvdata(dev);

	cancel_work_sync(&aw->work);
	aw->level = 0;
	aw8624_work(&aw->work);
}

static int aw8624_load_waveform(struct aw8624 *aw)
{
	unsigned int n = DIV_ROUND_CLOSEST(AW8624_SAMPLE_RATE * 10, aw->f0);
	u16 start = AW8624_RAM_BASE + AW8624_RAM_HEADER, end = start + n - 1;
	const struct reg_sequence head[] = {
		{ AW8624_BASE_ADDRH, AW8624_RAM_BASE >> 8 },
		{ AW8624_BASE_ADDRL, AW8624_RAM_BASE & 0xff },
		{ AW8624_RAMADDRH, AW8624_RAM_BASE >> 8 },
		{ AW8624_RAMADDRL, AW8624_RAM_BASE & 0xff },
		{ AW8624_RAMDATA, 1 },
		{ AW8624_RAMDATA, start >> 8 }, { AW8624_RAMDATA, start & 0xff },
		{ AW8624_RAMDATA, end >> 8 }, { AW8624_RAMDATA, end & 0xff },
	};
	unsigned int i;
	int err;

	err = regmap_set_bits(aw->regmap, AW8624_SYSCTRL, AW8624_SYSCTRL_RAMINIT);
	if (err)
		return err;
	err = regmap_multi_reg_write(aw->regmap, head, ARRAY_SIZE(head));
	for (i = 0; !err && i < n; i++) {
		/* Scaled up: the helper divides by the turn over 360 */
		s64 s = (s64)fixp_sin32_rad(i * 1000, n * 1000) * AW8624_AMPLITUDE;

		err = regmap_write(aw->regmap, AW8624_RAMDATA, (u8)(s8)(s >> 31));
	}
	if (err)
		return err;
	return regmap_clear_bits(aw->regmap, AW8624_SYSCTRL, AW8624_SYSCTRL_RAMINIT);
}

static int aw8624_init(struct aw8624 *aw)
{
	unsigned int id;
	int err;

	gpiod_set_value_cansleep(aw->reset, 0);
	usleep_range(1000, 2000);
	gpiod_set_value_cansleep(aw->reset, 1);
	usleep_range(3500, 4000);

	err = regmap_read(aw->regmap, AW8624_ID, &id);
	if (err)
		return err;
	if (id != AW8624_CHIPID)
		return -ENODEV;
	err = regmap_write(aw->regmap, AW8624_ID, AW8624_SOFT_RESET);
	if (err)
		return err;
	usleep_range(2000, 2500);

	/* No interrupt is used: the chip protects itself */
	err = regmap_write(aw->regmap, AW8624_SYSINTM, 0xff);
	if (err)
		return err;
	err = regmap_update_bits(aw->regmap, AW8624_SYSCTRL,
				 AW8624_SYSCTRL_WAVDAT_MASK | AW8624_SYSCTRL_PLAY_MASK |
				 AW8624_SYSCTRL_STANDBY, AW8624_SYSCTRL_STANDBY);
	if (err)
		return err;
	err = regmap_update_bits(aw->regmap, AW8624_PWMDBG,
				 AW8624_PWMDBG_MODE_MASK, AW8624_PWMDBG_24K);
	if (err)
		return err;
	/* These cut long effects off as if the output were stuck */
	err = regmap_clear_bits(aw->regmap, AW8624_PWMPRC, AW8624_PROTECT_ENABLE);
	if (err)
		return err;
	err = regmap_clear_bits(aw->regmap, AW8624_PRLVL, AW8624_PROTECT_ENABLE);
	if (err)
		return err;
	err = aw8624_load_waveform(aw);
	if (err)
		return err;
	err = regmap_write(aw->regmap, AW8624_WAVSEQ1, 1);
	if (err)
		return err;
	err = regmap_write(aw->regmap, AW8624_WAVSEQ2, 0);
	if (err)
		return err;
	return regmap_write(aw->regmap, AW8624_WAVLOOP1, AW8624_WAVLOOP1_FOREVER);
}

static int aw8624_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct aw8624 *aw;
	int err;

	aw = devm_kzalloc(dev, sizeof(*aw), GFP_KERNEL);
	if (!aw)
		return -ENOMEM;
	aw->client = client;

	err = device_property_read_u32(dev, "awinic,f0-preset", &aw->f0);
	if (err)
		return dev_err_probe(dev, err, "missing awinic,f0-preset\n");
	if (aw->f0 < 1000 || aw->f0 > 4000)
		return dev_err_probe(dev, -EINVAL, "bad awinic,f0-preset\n");

	aw->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(aw->reset))
		return dev_err_probe(dev, PTR_ERR(aw->reset), "no reset gpio\n");
	aw->regmap = devm_regmap_init_i2c(client, &aw8624_regmap_config);
	if (IS_ERR(aw->regmap))
		return dev_err_probe(dev, PTR_ERR(aw->regmap), "no regmap\n");
	err = aw8624_init(aw);
	if (err)
		return dev_err_probe(dev, err, "failed to start the chip\n");

	err = devm_work_autocancel(dev, &aw->work, aw8624_work);
	if (err)
		return err;
	aw->input = devm_input_allocate_device(dev);
	if (!aw->input)
		return -ENOMEM;
	aw->input->name = "aw8624-haptics";
	aw->input->id.bustype = BUS_I2C;
	aw->input->close = aw8624_close;
	input_set_drvdata(aw->input, aw);
	input_set_capability(aw->input, EV_FF, FF_RUMBLE);
	err = input_ff_create_memless(aw->input, NULL, aw8624_play);
	if (err)
		return err;
	return input_register_device(aw->input);
}

static const struct of_device_id aw8624_of_match[] = {
	{ .compatible = "awinic,aw8624" },
	{ }
};
MODULE_DEVICE_TABLE(of, aw8624_of_match);

static struct i2c_driver aw8624_driver = {
	.driver = {
		.name = "aw8624-haptics",
		.of_match_table = aw8624_of_match,
	},
	.probe = aw8624_probe,
};
module_i2c_driver(aw8624_driver);

MODULE_AUTHOR("LibilOS");
MODULE_DESCRIPTION("Awinic AW8624 LRA haptic driver");
MODULE_LICENSE("GPL");
