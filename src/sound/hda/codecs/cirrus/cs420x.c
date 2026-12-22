// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Cirrus Logic CS420x HD-audio codec
 *
 * Copyright (c) 2009 Takashi Iwai <tiwai@suse.de>
 */

#include <linux/acpi.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/workqueue.h>
#include <sound/core.h>
#include <linux/pci.h>
#include <sound/tlv.h>
#include <sound/hda_codec.h>
#include "hda_local.h"
#include "hda_auto_parser.h"
#include "hda_jack.h"
#include "../generic.h"

struct cs_spec {
	struct hda_gen_spec gen;

	unsigned int gpio_mask;
	unsigned int gpio_dir;
	unsigned int gpio_data;
	unsigned int gpio_eapd_hp; /* EAPD GPIO bit for headphones */
	unsigned int gpio_eapd_speaker; /* EAPD GPIO bit for speakers */
	unsigned int gpio_always_on; /* GPIO bits kept high in any jack state */

	bool mba6_hsmic; /* MacBookAir6,x combo-jack headset mic */
	bool hsmic_present; /* last headset mic probe result */
	int hsmic_hp_last; /* HP jack state at the last probe, -1: unknown */
	struct delayed_work hsmic_work;
	int hp_cached; /* last settled HP jack state, -1: unknown */
	struct delayed_work hp_verify_work;
	bool btn_enabled; /* headset button detection is on */
	bool btn_held; /* play/pause pressed and not released yet */
	unsigned long btn_last_event; /* jiffies of the last button event */
	bool btn_replug; /* the plug was out since the last probe result */
	unsigned long btn_settle; /* ignore the buttons until then (jiffies) */
	unsigned int hsmic_waits; /* probes postponed for the buttons */
	unsigned int hsmic_retries; /* probes repeated as no mic was found */
	struct hda_codec *codec;

	bool mba42_hsmic; /* MacBookAir4,2 headset mic (Mikey chip) */
	bool mikey_on; /* the Mikey chip identified a headset */
	bool mikey_in_reset; /* the Mikey chip is known to be in reset */
	bool mikey_mic; /* ... with a mic */
	bool mikey_want_hs; /* "Input Source" is the headset mic */
	bool mikey_jack; /* "Headset Mic" jack state */
	bool mikey_hs_sel; /* the headset mic is selected */
	int mikey_boost; /* pin 0x0d boost before the headset mic */
	struct mutex mikey_lock; /* Mikey chip accesses */
	u32 mikey_gpe; /* GPE of the Mikey interrupt (MKY0.H1IN) */
	bool mikey_gpe_installed; /* our handler is installed on it */
	bool mikey_btn_on; /* button interrupts enabled */
	u8 mikey_r8; /* CD3282 register 8 (button interrupt mask) */
	struct work_struct mikey_btn_work;
	unsigned long mikey_btn_since; /* jiffies when the buttons were enabled */
	unsigned long mikey_glitch; /* jiffies when P1IL last read 0 */
	int mikey_key; /* button pressed and not released yet */
	int mikey_report; /* button released, to report once confirmed */
	struct delayed_work mikey_key_work;
	bool mikey_redo; /* resumed from system sleep: identify again */
	unsigned int mikey_tries; /* failed identifications of this plug */
	unsigned int mikey_adap_tries; /* waits for the SMBus adapter */
	acpi_handle mikey_handle; /* ACPI device of the Mikey chip */
	struct delayed_work mikey_work;

	hda_nid_t vendor_nid;

	/* for MBP SPDIF control */
	int (*spdif_sw_put)(struct snd_kcontrol *kcontrol,
			    struct snd_ctl_elem_value *ucontrol);
};

/* available models with CS420x */
enum {
	CS420X_MBP53,
	CS420X_MBP55,
	CS420X_IMAC27,
	CS420X_GPIO_13,
	CS420X_GPIO_23,
	CS420X_MBP101,
	CS420X_MBP81,
	CS420X_MBA42,
	CS420X_MBA42_HSMIC,
	CS420X_AUTO,
	/* aliases */
	CS420X_IMAC27_122 = CS420X_GPIO_23,
	CS420X_APPLE = CS420X_GPIO_13,
};

/* Vendor-specific processing widget */
#define CS420X_VENDOR_NID	0x11
#define CS_DIG_OUT1_PIN_NID	0x10
#define CS_DIG_OUT2_PIN_NID	0x15
#define CS_DMIC1_PIN_NID	0x0e
#define CS_DMIC2_PIN_NID	0x12

/* coef indices */
#define IDX_SPDIF_STAT		0x0000
#define IDX_SPDIF_CTL		0x0001
#define IDX_ADC_CFG		0x0002
/* SZC bitmask, 4 modes below:
 * 0 = immediate,
 * 1 = digital immediate, analog zero-cross
 * 2 = digtail & analog soft-ramp
 * 3 = digital soft-ramp, analog zero-cross
 */
#define   CS_COEF_ADC_SZC_MASK		(3 << 0)
#define   CS_COEF_ADC_MIC_SZC_MODE	(3 << 0) /* SZC setup for mic */
#define   CS_COEF_ADC_LI_SZC_MODE	(3 << 0) /* SZC setup for line-in */
/* PGA mode: 0 = differential, 1 = signle-ended */
#define   CS_COEF_ADC_MIC_PGA_MODE	(1 << 5) /* PGA setup for mic */
#define   CS_COEF_ADC_LI_PGA_MODE	(1 << 6) /* PGA setup for line-in */
#define IDX_DAC_CFG		0x0003
/* SZC bitmask, 4 modes below:
 * 0 = Immediate
 * 1 = zero-cross
 * 2 = soft-ramp
 * 3 = soft-ramp on zero-cross
 */
#define   CS_COEF_DAC_HP_SZC_MODE	(3 << 0) /* nid 0x02 */
#define   CS_COEF_DAC_LO_SZC_MODE	(3 << 2) /* nid 0x03 */
#define   CS_COEF_DAC_SPK_SZC_MODE	(3 << 4) /* nid 0x04 */

#define IDX_BEEP_CFG		0x0004
/* 0x0008 - test reg key */
/* 0x0009 - 0x0014 -> 12 test regs */
/* 0x0015 - visibility reg */

/* Cirrus Logic CS4208 */
#define CS4208_VENDOR_NID	0x24

static inline int cs_vendor_coef_get(struct hda_codec *codec, unsigned int idx)
{
	struct cs_spec *spec = codec->spec;

	snd_hda_codec_write(codec, spec->vendor_nid, 0,
			    AC_VERB_SET_COEF_INDEX, idx);
	return snd_hda_codec_read(codec, spec->vendor_nid, 0,
				  AC_VERB_GET_PROC_COEF, 0);
}

static inline void cs_vendor_coef_set(struct hda_codec *codec, unsigned int idx,
				      unsigned int coef)
{
	struct cs_spec *spec = codec->spec;

	snd_hda_codec_write(codec, spec->vendor_nid, 0,
			    AC_VERB_SET_COEF_INDEX, idx);
	snd_hda_codec_write(codec, spec->vendor_nid, 0,
			    AC_VERB_SET_PROC_COEF, coef);
}

/*
 * auto-mute and auto-mic switching
 * CS421x auto-output redirecting
 * HP/SPK/SPDIF
 */

/*
 * MacBookAir6,x headset mic presence detection
 *
 * Pin 0x18 never reports presence. The macOS driver instead probes the
 * mic line with a comparator of the vendor widget: with the comparator
 * enabled, bit 8 of coefficient 0x1f reads back set if a mic is
 * connected, and it must read clear again once the comparator is off
 * (3-pole headphones keep the bit set in both states). The mic bias of
 * pin 0x18 has to be on for the probe.
 */
#define CS4208_HSMIC_PIN	0x18
#define CS4208_HSMIC_RETRIES	3
#define CS4208_HSMIC_RETRY_MS	700	/* below the 1 s autosuspend delay */

static bool cs4208_mba6_hsmic_probe(struct hda_codec *codec)
{
	unsigned int coef_1c, coef_1d, vstate, on, off;

	coef_1d = cs_vendor_coef_get(codec, 0x1d);
	cs_vendor_coef_set(codec, 0x1d, (coef_1d & ~0x3e) | 0x34);
	vstate = snd_hda_codec_read(codec, CS4208_VENDOR_NID, 0, 0xff1, 0);
	snd_hda_codec_write(codec, CS4208_VENDOR_NID, 0, 0x7f1,
			    vstate & 0xff7f);
	coef_1c = cs_vendor_coef_get(codec, 0x1c);
	cs_vendor_coef_set(codec, 0x1c, coef_1c | 0x2000);
	msleep(20);
	on = cs_vendor_coef_get(codec, 0x1f);
	cs_vendor_coef_set(codec, 0x1d,
			   cs_vendor_coef_get(codec, 0x1d) & ~0x3e);
	off = cs_vendor_coef_get(codec, 0x1f);

	cs_vendor_coef_set(codec, 0x1c, coef_1c);
	snd_hda_codec_write(codec, CS4208_VENDOR_NID, 0, 0x7f1,
			    vstate & 0xffff);
	cs_vendor_coef_set(codec, 0x1d, coef_1d);

	codec_dbg(codec, "headset mic probe: 0x1f on=0x%x off=0x%x\n",
		  on, off);
	return (on & 0x100) && !(off & 0x100);
}

/*
 * Feed the probe result into the jack table in place of the empty pin
 * sense, so that both the "Mic Jack" control and the generic auto-mic
 * switch follow it.
 */
static void cs4208_mba6_hsmic_apply(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	struct hda_jack_tbl *jack;

	jack = snd_hda_jack_tbl_get(codec, CS4208_HSMIC_PIN);
	if (!jack)
		return;
	jack->pin_sense = spec->hsmic_present ? AC_PINSENSE_PRESENCE : 0;
	jack->jack_dirty = 0;
}

static void cs4208_mba6_hsmic_set(struct hda_codec *codec, bool present)
{
	struct cs_spec *spec = codec->spec;
	struct hda_jack_callback *cb;
	struct hda_jack_tbl *jack;

	spec->hsmic_present = present;
	cs4208_mba6_hsmic_apply(codec);
	jack = snd_hda_jack_tbl_get(codec, CS4208_HSMIC_PIN);
	if (jack) {
		/*
		 * Run the pin's callbacks (path power, auto-mic) like an
		 * unsolicited event would, but without marking the jack
		 * dirty, which would re-read the hardware pin sense.
		 */
		for (cb = jack->callback; cb; cb = cb->next) {
			cb->jack = jack;
			cb->unsol_res = 0;
			cb->func(codec, cb);
		}
	}
	snd_hda_jack_report_sync(codec);
}

/*
 * MacBookAir6,x headset buttons
 *
 * The vendor widget detects a short of the headset mic line (the
 * play/pause button of any headset with a mic) and reports it with its
 * own unsolicited response: vendor verb 0x7f1 enables it, the low six
 * bits of its value being the tag. The macOS driver enables it after
 * the headset was identified, with the sequence of
 * cs4208_mba6_btn_enable(). Bit 6 of the event is set on a press and
 * bit 7 on the release. Presses with bit 9 or 11 set are dropped: most
 * events caused by the plug contacts moving (a "press" when the plug is
 * pulled out) carry them, and real presses do not, except bit 11 on a
 * quick second press (see below). The codec also decodes the volume buttons of headsets that
 * have them: bit 2 is set when volume up is pressed, bit 1 for volume
 * down and bit 5 on their release; the macOS driver ignores them while
 * bit 11 is set, and so does this one.
 *
 * With a plug pushed in slowly, enabling the detection can also cause a
 * press that reads exactly like a real one (0x41), almost always 20-30 ms
 * later, and also when it is enabled again for the same plug after its
 * contacts moved. So the buttons are ignored for 100 ms each time the
 * detection is enabled, and from an unplug until a second after the
 * detection is enabled for the new plug, while it settles. The longer
 * time is not used each time because the detection is enabled again at
 * each codec resume, including the one caused by a press, where it would
 * drop real presses.
 *
 * The stock jack layer reports a button as a press immediately followed
 * by a release, so each press is reported as one key click when it
 * happens; a held button is one click.
 *
 * The coefficients used by the detection make the mic presence probe
 * fail, and the codec keeps them over a warm reboot or a driver reload,
 * so before each probe they are set back to their idle values (measured
 * before the detection was ever enabled), and the detection is enabled
 * again when a mic is found. A pressed button shorts the mic line and
 * the probe would take the headset for headphones, so the probe waits
 * while a button is held or was used in the last second (at most 30
 * seconds). A button held while plugging in is not known yet, so "no
 * mic" is only believed after a few probes. Presses less than about
 * 100 ms after a release also carry bit 11 and are not reported.
 *
 * Vendor coefficient accesses (an index write followed by a data
 * access) are only made from cs_init(), from cs_remove() once the works
 * are disabled, and from hsmic_work, which holds a power reference while
 * it runs, so they cannot interleave with a runtime resume; on system
 * sleep, cs_suspend() waits for a running hsmic_work. The button
 * callback only reads the event and does not access the codec.
 */
#define CS4208_BTN_ENABLE_MS	100	/* buttons ignored once enabled */
#define CS4208_BTN_SETTLE_MS	1000	/* the same, after a new plug */

#define CS4208_BTN_EV_VOLDOWN	BIT(1)	/* volume down pressed */
#define CS4208_BTN_EV_VOLUP	BIT(2)	/* volume up pressed */
#define CS4208_BTN_EV_VOL_RELEASE BIT(5) /* volume button released */
#define CS4208_BTN_EV_PRESS	BIT(6)	/* mic line shorted (play/pause) */
#define CS4208_BTN_EV_RELEASE	BIT(7)	/* mic line released */
#define CS4208_BTN_EV_PLUG	BIT(9)	/* plug contacts moving */
#define CS4208_BTN_EV_NOISE	BIT(11)	/* release or spurious short */

static const struct hda_jack_keymap cs4208_mba6_btn_keymap[] = {
	{ SND_JACK_BTN_0, KEY_PLAYPAUSE },
	{ SND_JACK_BTN_2, KEY_VOLUMEUP },
	{ SND_JACK_BTN_3, KEY_VOLUMEDOWN },
	{}
};

static void cs4208_mba6_hsbias_clamp(struct hda_codec *codec, bool on)
{
	unsigned int coef = cs_vendor_coef_get(codec, 0x1c);

	if (on)
		coef |= 0x142;
	else
		coef = (coef & ~0x142) | 0x102;
	cs_vendor_coef_set(codec, 0x1c, coef);
}

static void cs4208_mba6_btn_enable(struct hda_codec *codec, bool new_plug)
{
	struct cs_spec *spec = codec->spec;
	struct hda_jack_tbl *jack;
	unsigned long settle;
	unsigned int coef, pinctl;

	jack = snd_hda_jack_tbl_get(codec, CS4208_VENDOR_NID);
	if (!jack || spec->btn_enabled)
		return;

	coef = cs_vendor_coef_get(codec, 0x1c);
	cs_vendor_coef_set(codec, 0x1c, coef & ~0x1000);
	if (cs_vendor_coef_get(codec, 0x1f) & 0x800) {
		msleep(125);
		if (cs_vendor_coef_get(codec, 0x1f) & 0x800)
			codec_dbg(codec, "headset buttons: line still busy\n");
	}
	snd_hda_codec_write(codec, CS4208_VENDOR_NID, 0, 0x7f1,
			    AC_USRSP_EN | jack->tag);
	coef = cs_vendor_coef_get(codec, 0x1d);
	cs_vendor_coef_set(codec, 0x1d, (coef & ~0x3ffe) | 0x0ff4);
	/* restart the mic bias with the clamp off, as the macOS driver */
	cs4208_mba6_hsbias_clamp(codec, false);
	pinctl = snd_hda_codec_read(codec, CS4208_HSMIC_PIN, 0,
				    AC_VERB_GET_PIN_WIDGET_CONTROL, 0);
	snd_hda_codec_write(codec, CS4208_HSMIC_PIN, 0,
			    AC_VERB_SET_PIN_WIDGET_CONTROL,
			    pinctl & ~AC_PINCTL_VREFEN);
	coef = cs_vendor_coef_get(codec, 0x1c);
	cs_vendor_coef_set(codec, 0x1c, coef | 0x5000);
	snd_hda_codec_write(codec, CS4208_HSMIC_PIN, 0,
			    AC_VERB_SET_PIN_WIDGET_CONTROL, pinctl);
	cs4208_mba6_hsbias_clamp(codec, true);
	WRITE_ONCE(spec->btn_last_event, jiffies - msecs_to_jiffies(1000));
	settle = jiffies + msecs_to_jiffies(new_plug ? CS4208_BTN_SETTLE_MS :
						       CS4208_BTN_ENABLE_MS);
	if (time_after(settle, spec->btn_settle))
		WRITE_ONCE(spec->btn_settle, settle);
	WRITE_ONCE(spec->btn_enabled, true);
	codec_dbg(codec, "headset buttons on\n");
}

/* also clears what an earlier driver instance may have left enabled */
static void cs4208_mba6_btn_disable(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	unsigned int coef;

	if (spec->btn_enabled)
		codec_dbg(codec, "headset buttons off\n");
	WRITE_ONCE(spec->btn_enabled, false);
	WRITE_ONCE(spec->btn_held, false);
	snd_hda_codec_write(codec, CS4208_VENDOR_NID, 0, 0x7f1, 0);
	coef = cs_vendor_coef_get(codec, 0x1c);
	cs_vendor_coef_set(codec, 0x1c, coef & ~0x5040);
	coef = cs_vendor_coef_get(codec, 0x1d);
	cs_vendor_coef_set(codec, 0x1d, (coef & ~0x3ffe) | 0x0bde);
}

static void cs4208_mba6_btn_cb(struct hda_codec *codec,
			       struct hda_jack_callback *cb)
{
	struct cs_spec *spec = codec->spec;
	unsigned int ev = cb->unsol_res & ~AC_UNSOL_RES_TAG;
	bool settling;
	int btn = 0;

	if (!READ_ONCE(spec->btn_enabled)) {
		codec_dbg(codec, "headset button event 0x%x ignored\n", ev);
		return;
	}
	WRITE_ONCE(spec->btn_last_event, jiffies);
	if (ev & (CS4208_BTN_EV_RELEASE | CS4208_BTN_EV_VOL_RELEASE |
		  CS4208_BTN_EV_PLUG))
		WRITE_ONCE(spec->btn_held, false);
	settling = READ_ONCE(spec->btn_replug) ||
		   time_before(jiffies, READ_ONCE(spec->btn_settle));
	if (!(ev & (CS4208_BTN_EV_NOISE | CS4208_BTN_EV_PLUG))) {
		if (ev & CS4208_BTN_EV_VOLUP)
			btn = SND_JACK_BTN_2;
		else if (ev & CS4208_BTN_EV_VOLDOWN)
			btn = SND_JACK_BTN_3;
	}
	if (btn) {
		codec_dbg(codec, "headset button: volume %s (0x%x)%s\n",
			  btn == SND_JACK_BTN_2 ? "up" : "down", ev,
			  settling ? ", ignored" : "");
		WRITE_ONCE(spec->btn_held, true);
		if (settling)
			return;
		snd_hda_jack_set_button_state(codec, CS4208_VENDOR_NID, btn);
		return;
	}
	if (!(ev & CS4208_BTN_EV_PRESS))
		return;
	if (!(ev & CS4208_BTN_EV_PLUG))
		WRITE_ONCE(spec->btn_held, true);
	if (settling || (ev & (CS4208_BTN_EV_PLUG | CS4208_BTN_EV_NOISE))) {
		codec_dbg(codec, "headset button: spurious press 0x%x\n", ev);
		return;
	}
	codec_dbg(codec, "headset button: play/pause (0x%x)\n", ev);
	snd_hda_jack_set_button_state(codec, CS4208_VENDOR_NID,
				      SND_JACK_BTN_0);
}

/* is a button in use, so that the mic probe must wait? */
static bool cs4208_mba6_btn_busy(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	bool lost;

	hda_nid_t hp_pin = spec->gen.autocfg.hp_pins[0];

	if (!spec->btn_enabled)
		return false;
	/* no plug, no button: the mic is gone, probe at once */
	if (!hp_pin || !snd_hda_jack_detect(codec, hp_pin))
		return false;
	/*
	 * No button event can come if the codec lost its state (system
	 * sleep). The read also keeps the codec from runtime-suspending,
	 * which would cancel the postponed probe.
	 */
	snd_hda_power_up(codec);
	lost = !snd_hda_codec_read(codec, CS4208_VENDOR_NID, 0, 0xff1, 0);
	snd_hda_power_down(codec);
	if (lost) {
		WRITE_ONCE(spec->btn_held, false);
		return false;
	}
	return READ_ONCE(spec->btn_held) ||
	       time_before(jiffies, READ_ONCE(spec->btn_last_event) +
				    msecs_to_jiffies(1000));
}

static void cs4208_mba6_hsmic_work(struct work_struct *work)
{
	struct cs_spec *spec = container_of(to_delayed_work(work),
					    struct cs_spec, hsmic_work);
	struct hda_codec *codec = spec->codec;
	hda_nid_t hp_pin = spec->gen.autocfg.hp_pins[0];
	bool present = false;
	bool replug, hp;

	/* a pressed button shorts the mic line: probe once it is idle */
	if (spec->hsmic_waits < 100 && cs4208_mba6_btn_busy(codec)) {
		if (!spec->hsmic_waits++)
			codec_dbg(codec, "headset mic probe postponed (buttons in use)\n");
		mod_delayed_work(system_wq, &spec->hsmic_work,
				 msecs_to_jiffies(300));
		return;
	}
	spec->hsmic_waits = 0;

	snd_hda_power_up(codec);
	cs4208_mba6_btn_disable(codec);
	/* act on the settled HP state, not on the one that scheduled us */
	/* taken before the HP state is read, so that no unplug is missed */
	replug = xchg(&spec->btn_replug, false);
	hp = hp_pin && snd_hda_jack_detect(codec, hp_pin);
	if (hp) {
		snd_hda_codec_write(codec, CS4208_HSMIC_PIN, 0,
				    AC_VERB_SET_POWER_STATE, AC_PWRST_D0);
		msleep(20);
		present = cs4208_mba6_hsmic_probe(codec);
	}
	if (hp && !present && (spec->hsmic_present || replug) &&
	    spec->hsmic_retries < CS4208_HSMIC_RETRIES) {
		/* keep the last state until this is certain */
		spec->hsmic_retries++;
		codec_dbg(codec, "headset mic not found, retrying\n");
		if (replug)
			WRITE_ONCE(spec->btn_replug, true);
		/* not mod_: an HP jack event may have queued it sooner */
		queue_delayed_work(system_wq, &spec->hsmic_work,
				   msecs_to_jiffies(CS4208_HSMIC_RETRY_MS));
		goto out;
	}
	if (!hp && replug)
		WRITE_ONCE(spec->btn_replug, true);
	replug |= !spec->hsmic_present;
	if (present != spec->hsmic_present) {
		codec_dbg(codec, "headset mic %s\n",
			  present ? "present" : "absent");
		cs4208_mba6_hsmic_set(codec, present);
	}
	if (present)
		cs4208_mba6_btn_enable(codec, replug);
out:
	snd_hda_power_down(codec);
}

static void cs4208_mba6_hsmic_update(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	hda_nid_t hp_pin = spec->gen.autocfg.hp_pins[0];
	int hp;

	if (!hp_pin)
		return;
	hp = snd_hda_jack_detect(codec, hp_pin);
	if (hp == spec->hsmic_hp_last)
		return;
	spec->hsmic_hp_last = hp;
	spec->hsmic_retries = 0;
	/*
	 * Debounce: when the codec resumes, the HP pin sense reads
	 * "unplugged" for about 50-100 ms. Re-check once the state has
	 * settled (the macOS driver also waits 500 ms before probing) and
	 * only report a change of the mic state.
	 */
	mod_delayed_work(system_wq, &spec->hsmic_work,
			 msecs_to_jiffies(hp ? 500 : 300));
}

/*
 * Own HP jack callback: the automute hook is not called when
 * userspace disables "Auto-Mute Mode".
 */
static void cs4208_mba6_hp_jack_cb(struct hda_codec *codec,
				   struct hda_jack_callback *cb)
{
	struct cs_spec *spec = codec->spec;

	spec->hp_cached = snd_hda_jack_detect(codec,
					      spec->gen.autocfg.hp_pins[0]);
	if (!spec->hp_cached) {
		WRITE_ONCE(spec->btn_held, false);
		WRITE_ONCE(spec->btn_replug, true);
	}
	cs4208_mba6_hsmic_update(codec);
}

/*
 * The HP pin sense reads "unplugged" for about 50-100 ms right after the
 * codec resumes, which made userspace switch the output to the speaker
 * and back at every resume. Keep the last settled HP state over resume
 * (see cs_init()) and verify it once the sense has settled.
 */
static void cs4208_mba6_hp_verify_work(struct work_struct *work)
{
	struct cs_spec *spec = container_of(to_delayed_work(work),
					    struct cs_spec, hp_verify_work);
	struct hda_codec *codec = spec->codec;
	hda_nid_t hp_pin = spec->gen.autocfg.hp_pins[0];
	struct hda_jack_callback *cb;
	struct hda_jack_tbl *jack;
	int hp;

	jack = snd_hda_jack_tbl_get(codec, hp_pin);
	if (!jack)
		return;
	snd_hda_power_up(codec);
	jack->jack_dirty = 1;
	hp = snd_hda_jack_detect(codec, hp_pin);
	if (hp != spec->hp_cached) {
		/* a real plug change while the codec was suspended */
		for (cb = jack->callback; cb; cb = cb->next) {
			cb->jack = jack;
			cb->unsol_res = 0;
			cb->func(codec, cb);
		}
	}
	/* a button event may have reported the false state meanwhile */
	snd_hda_jack_report_sync(codec);
	snd_hda_power_down(codec);
}

static void cs4208_mba6_hp_resume_hold(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	hda_nid_t hp_pin = spec->gen.autocfg.hp_pins[0];
	struct hda_jack_tbl *jack;

	if (!hp_pin || spec->hp_cached < 0)
		return;
	jack = snd_hda_jack_tbl_get(codec, hp_pin);
	if (!jack)
		return;
	jack->pin_sense = spec->hp_cached ? AC_PINSENSE_PRESENCE : 0;
	jack->jack_dirty = 0;
	mod_delayed_work(system_wq, &spec->hp_verify_work,
			 msecs_to_jiffies(200));
}

/*
 * MacBookAir4,2 headset mic
 *
 * The headset mic reaches pin 0x0d together with the internal mic.
 * Bits 12:11 of coefficient IDX_ADC_CFG select what ADC 0x06 records:
 * 01 is the headset mic on both channels, 10 the internal mic on both
 * channels, and 00 (the generic value) the headset mic on the left
 * channel and the internal mic on the right one.
 *
 * The mic bias comes from an Apple "Mikey" chip, a TI CD3282 at address
 * 0x39 of the PCH SMBus, behind a TI TS3A8235 jack switch at 0x3b. The
 * ACPI device MKY0 holds it in reset through its H1EN method. When the
 * HP jack is plugged, run the headset identification sequence of the
 * macOS driver on these chips, with its delays, and select the headset mic
 * if one is found. A poor contact of the jack makes the identification
 * fail (no remote, no mic) until the plug is re-seated.
 *
 * Never write TS3A8235 register 3 (status) or register 2 with bits 2:0
 * cleared: headphone playback is distorted in that switch state.
 */
#define MBA42_MIKEY_PATH	"\\_SB.PCI0.SBUS.BUS0.MKY0"
#define MBA42_CD3282		0x39
#define MBA42_TS3A8235		0x3b
#define MBA42_ADC_SEL_MASK	GENMASK(12, 11)
#define MBA42_ADC_SEL_HEADSET	BIT(11)
#define MBA42_ADC_SEL_INTERNAL	BIT(12)
#define MBA42_MIC_PIN		0x0d
#define MBA42_HSMIC_BOOST	3 /* +30 dB: speech at about -34 dBFS */

struct mikey_io {
	struct i2c_adapter *adap;
	int err; /* first error; once set, nothing more is written */
};

static u8 mikey_rd(struct mikey_io *io, u16 addr, u8 reg)
{
	union i2c_smbus_data data;
	int i, err = 0;

	if (io->err)
		return 0;
	for (i = 0; i < 2; i++) {
		fsleep(1000); /* as the macOS driver does before each read */
		err = i2c_smbus_xfer(io->adap, addr, 0, I2C_SMBUS_READ, reg,
				     I2C_SMBUS_BYTE_DATA, &data);
		if (!err)
			return data.byte;
	}
	io->err = err;
	return 0;
}

static void mikey_wr(struct mikey_io *io, u16 addr, u8 reg, u8 val)
{
	union i2c_smbus_data data = { .byte = val };

	if (io->err)
		return;
	io->err = i2c_smbus_xfer(io->adap, addr, 0, I2C_SMBUS_WRITE, reg,
				 I2C_SMBUS_BYTE_DATA, &data);
}

#define cd_rd(io, reg)		mikey_rd(io, MBA42_CD3282, reg)
#define cd_wr(io, reg, v)	mikey_wr(io, MBA42_CD3282, reg, v)
#define ts_rd(io, reg)		mikey_rd(io, MBA42_TS3A8235, reg)
#define ts_wr(io, reg, v)	mikey_wr(io, MBA42_TS3A8235, reg, v)

/* mic bias regulator: level 1 (idle) or 3 (mic probe) */
static void mikey_set_ldo(struct mikey_io *io, u8 level)
{
	cd_wr(io, 0, (cd_rd(io, 0) & 0xf8) | 0x04);
	fsleep(1000);
	cd_wr(io, 2, cd_rd(io, 2) & 0xfe);
	cd_wr(io, 0, (cd_rd(io, 0) & 0xf8) | 0x04 | level);
	fsleep(10000);
}

/* jack switch position (never 0: see above) */
static void mikey_ts_switch(struct mikey_io *io, int pos)
{
	static const u8 sw[] = { 0x02, 0x03, 0x06 };

	ts_wr(io, 2, (ts_rd(io, 2) & 0xf8) | sw[pos] | 0x48);
	fsleep(10000);
}

static void mikey_ts_ramp(struct mikey_io *io, bool on)
{
	u8 v = ts_rd(io, 2);

	ts_wr(io, 2, on ? v | 0x40 : v & 0xbf);
}

/* is there a mic with the jack switch in position @pos? */
static bool mikey_mic_probe(struct mikey_io *io, int pos)
{
	u8 status;

	mikey_set_ldo(io, 1);
	fsleep(50000);
	mikey_ts_switch(io, pos);
	mikey_ts_ramp(io, false);
	cd_wr(io, 1, (cd_rd(io, 1) & 0xc0) | 0x17);
	cd_wr(io, 0, (cd_rd(io, 0) & 0x87) | 0x10);
	mikey_set_ldo(io, 3);
	fsleep(50000);
	status = cd_rd(io, 0x0c);
	mikey_set_ldo(io, 1);
	return !(status & 0x02);
}

/* 0: off, 2: headset with a mic, 3: headset with a mic and a remote */
static void mikey_detect_mode(struct mikey_io *io, int mode)
{
	static const u8 r0[] = { 0x00, 0x52, 0xbe, 0xbf };
	u8 bit7 = cd_rd(io, 0) & 0x80;
	u8 r2, delay;

	if (mode >= 2) {
		cd_wr(io, 0, bit7 | 0x04);
		fsleep(1000);
	}
	r2 = cd_rd(io, 2);
	cd_wr(io, 2, mode == 2 ? r2 | 0x01 : r2 & 0xfe);
	cd_wr(io, 0, bit7 | r0[mode]);
	delay = 4 * (cd_rd(io, 5) & 0x1f);
	fsleep((delay ? delay : 1) * 1000);
	cd_rd(io, 0x0b); /* result unused: the read is part of the sequence */
}

static int mikey_acpi_h1en(struct cs_spec *spec, bool on)
{
	acpi_status status;

	status = acpi_execute_simple_method(spec->mikey_handle, "H1EN", on);
	return ACPI_SUCCESS(status) ? 0 : -EIO;
}

/* identification results */
enum {
	MIKEY_NONE,		/* no mic found: maybe a poor contact */
	MIKEY_HEADPHONES,	/* clearly headphones without a mic */
	MIKEY_MIC,		/* a headset mic */
	MIKEY_REMOTE,		/* a headset mic and a remote */
};

/*
 * Identify the plugged headset. Returns one of the results above (with
 * no mic, the chip is back in reset) or a negative error.
 */
static int mikey_identify(struct cs_spec *spec, struct mikey_io *io)
{
	struct hda_codec *codec = spec->codec;
	int code, i, err, ret = MIKEY_NONE;
	u8 id, id_a, id_b, ev, status;

	/* start from reset */
	if (!spec->mikey_in_reset) {
		if (mikey_acpi_h1en(spec, false))
			return -EIO;
		fsleep(100000);
	}
	spec->mikey_in_reset = false;
	if (mikey_acpi_h1en(spec, true))
		return -EIO;
	fsleep(1000);
	/* only the 3-register TS3A8235 of this machine has been tried */
	id = ts_rd(io, 1);
	if (io->err || id) {
		codec_info(codec, "Mikey: jack switch id 0x%x unsupported\n", id);
		goto off;
	}
	cd_rd(io, 0);
	/* macOS waits 700 ms; 150 ms was enough in tests */
	fsleep(300000);

	/*
	 * Plug orientation: which switch position finds the mic. Position 1
	 * swaps the ground and mic contacts, which is audible on the
	 * headphones: the macOS driver probes both, but only probe it when
	 * position 0 (CTIA, most headsets) finds no mic.
	 */
	code = mikey_mic_probe(io, 0) << 1;
	if (!code) {
		fsleep(50000);
		code = mikey_mic_probe(io, 1);
	}
	mikey_ts_ramp(io, true);
	mikey_set_ldo(io, 1);
	fsleep(50000);
	mikey_ts_switch(io, code == 1);

	codec_dbg(codec, "Mikey: orientation %d\n", code);
	cd_rd(io, 0x0d);
	cd_rd(io, 0x0e);
	cd_wr(io, 4, (cd_rd(io, 4) & 0xc0) | 0x22);
	cd_wr(io, 2, (cd_rd(io, 2) & 0x87) | 0x48);
	cd_wr(io, 1, (cd_rd(io, 1) & 0xc0) | 0x34);
	mikey_detect_mode(io, 3);
	for (i = 0, ev = 0; i < 5 && !io->err; i++) {
		ev = cd_rd(io, 0x0e);
		if (ev & 0x18)
			break;
		fsleep(60000);
	}
	/*
	 * Read the headset id (0x0a, 0x0b) whether or not the debug messages
	 * are enabled, so that the chip sees the same sequence either way.
	 */
	id_a = cd_rd(io, 0x0a);
	id_b = cd_rd(io, 0x0b);
	codec_dbg(codec, "Mikey: mode 3, event 0x%x after %d polls, id 0x%x/0x%x\n",
		  ev, i, id_a, id_b);
	if (ev & 0x08) {
		fsleep(5000);
		status = cd_rd(io, 0x0c);
		id_a = cd_rd(io, 0x0a);
		id_b = cd_rd(io, 0x0b);
		codec_dbg(codec, "Mikey: remote, id 0x%x/0x%x, status 0x%x\n",
			  id_a, id_b, status);
		if (!io->err && (status & 0x02))
			return MIKEY_REMOTE;
	} else {
		status = cd_rd(io, 0x0c);
		codec_dbg(codec, "Mikey: no remote, status 0x%x\n", status);
		if (!io->err && (status & 0x03) == 0x02) {
			mikey_detect_mode(io, 0);
			fsleep(200000);
			mikey_detect_mode(io, 2);
			fsleep(5000);
			status = cd_rd(io, 0x0c);
			codec_dbg(codec, "Mikey: mode 2, status 0x%x\n", status);
			if (!io->err && (status & 0x02))
				return MIKEY_MIC;
		}
		/*
		 * Plain headphones found no mic in either plug orientation
		 * and read event 0x90 (no remote, bit 6 clear) with both
		 * status bits set. A headset with a poor contact read event
		 * 0xd0 and found a mic in both orientations, sometimes also
		 * with both status bits set. Seen with one pair of each only.
		 */
		if (!io->err && code == 0 && (ev & 0x50) == 0x10 &&
		    (status & 0x03) == 0x03)
			ret = MIKEY_HEADPHONES;
	}
off:
	err = io->err;
	io->err = 0;
	mikey_detect_mode(io, 0);
	spec->mikey_in_reset = !mikey_acpi_h1en(spec, false);
	return err ? err : ret;
}

static int mikey_find_adapter(struct device *dev, void *data)
{
	struct i2c_adapter *adap = i2c_verify_adapter(dev);
	acpi_handle *sbus = data;

	if (!adap || !adap->dev.parent ||
	    ACPI_HANDLE(adap->dev.parent) != *sbus)
		return 0;
	return adap->nr + 1;
}

/* the SMBus adapter the MKY0 device sits on (\_SB.PCI0.SBUS) */
static struct i2c_adapter *mikey_get_adapter(struct cs_spec *spec)
{
	acpi_handle bus0, sbus;
	int nr;

	if (ACPI_FAILURE(acpi_get_parent(spec->mikey_handle, &bus0)) ||
	    ACPI_FAILURE(acpi_get_parent(bus0, &sbus)))
		return NULL;
	nr = i2c_for_each_dev(&sbus, mikey_find_adapter);
	return nr > 0 ? i2c_get_adapter(nr - 1) : NULL;
}

/*
 * Headset buttons
 *
 * The CD3282 reports the buttons in register 0x0d and pulls its interrupt
 * line, the H1 GPE of MKY0 (level-triggered, active low), until the
 * register is read. Bit 6 is a press of the centre button and bit 7 its
 * release; bits 3:0 give the tone button pressed (bit 1 volume up, bit 0
 * volume down) and bit 4 its release. Register 8 masks the bits; like the
 * macOS driver, unmask the release of the centre button only while it is
 * pressed. Each press is reported as one key click.
 *
 * Moving the plug in or out drags its contacts over the mic line, which
 * the chip reports as presses of the centre button. So:
 * - like the macOS driver, ignore the buttons while the jack-present line
 *   of the chip (P1IL) reads 0. It flickers while the plug moves, so also
 *   for a second after it read 0, and during the first second after the
 *   headset was identified, while the plug settles;
 * - report a button when it is released, if the HP jack still reports
 *   the plug in then and 100 ms later, and P1IL did not read 0 meanwhile:
 *   an unplug often starts with a "press" that P1IL still sees as plugged;
 * - a tone release (bit 4) without a tone press follows the contacts
 *   moving: drop the centre press it comes with.
 */
#define MBA42_KEY_CONFIRM_MS	100
#define MBA42_BTN_SETTLE_MS	1000
static const struct hda_jack_keymap cs420x_mba42_btn_keymap[] = {
	{ SND_JACK_BTN_0, KEY_PLAYPAUSE },
	{ SND_JACK_BTN_2, KEY_VOLUMEUP },
	{ SND_JACK_BTN_3, KEY_VOLUMEDOWN },
	{}
};

static u32 cs420x_mba42_gpe_handler(acpi_handle gpe_device, u32 gpe,
				    void *data)
{
	struct cs_spec *spec = data;

	/* the GPE stays disabled until the work has read the event */
	schedule_work(&spec->mikey_btn_work);
	return ACPI_INTERRUPT_HANDLED;
}

/* jack-present line of the chip; if it cannot be read, rely on the HP jack */
static bool mikey_plug_present(struct cs_spec *spec)
{
	unsigned long long val;

	if (ACPI_FAILURE(acpi_evaluate_integer(spec->mikey_handle, "P1IL",
					       NULL, &val)))
		return true;
	return val;
}

static void cs420x_mba42_key_work(struct work_struct *work)
{
	struct cs_spec *spec = container_of(to_delayed_work(work),
					    struct cs_spec, mikey_key_work);
	struct hda_codec *codec = spec->codec;
	int key = xchg(&spec->mikey_report, 0);
	bool hp, present;

	if (!key || !READ_ONCE(spec->mikey_btn_on))
		return;
	present = mikey_plug_present(spec);
	snd_hda_power_up(codec);
	hp = snd_hda_jack_detect(codec, spec->gen.autocfg.hp_pins[0]);
	/* P1IL read 0 since the release was queued: the plug moved */
	if (time_after(READ_ONCE(spec->mikey_glitch) +
		       msecs_to_jiffies(MBA42_KEY_CONFIRM_MS), jiffies))
		present = false;
	if (hp && present) {
		snd_hda_jack_set_button_state(codec, CS420X_VENDOR_NID, key);
		snd_hda_jack_report_sync(codec);
	} else {
		codec_dbg(codec, "Mikey: button 0x%x dropped (unplugged)\n",
			  key);
	}
	snd_hda_power_down(codec);
}

/* called with mikey_lock held */
static void mikey_btn_disable(struct cs_spec *spec)
{
	if (!spec->mikey_btn_on)
		return;
	WRITE_ONCE(spec->mikey_btn_on, false);
	cancel_delayed_work(&spec->mikey_key_work);
	acpi_disable_gpe(NULL, spec->mikey_gpe);
}

static void cs420x_mba42_btn_work(struct work_struct *work)
{
	struct cs_spec *spec = container_of(work, struct cs_spec,
					    mikey_btn_work);
	struct hda_codec *codec = spec->codec;
	struct mikey_io io = { };
	bool present, ok, tone;
	u8 ev;

	mutex_lock(&spec->mikey_lock);
	/* disabled meanwhile: finishing the GPE leaves it disabled */
	if (!spec->mikey_btn_on)
		goto out;
	present = mikey_plug_present(spec);
	io.adap = mikey_get_adapter(spec);
	if (!io.adap)
		io.err = -ENODEV;
	cd_rd(&io, 0x0e);
	ev = cd_rd(&io, 0x0d) & ~spec->mikey_r8 & 0xdf;
	if (io.err) {
		/*
		 * The line stays asserted until 0x0d is read: re-enabling
		 * the GPE would make it fire again at once. Seen on resume,
		 * before the chip is identified again.
		 */
		codec_dbg(codec, "Mikey: cannot read the buttons (%d), disabling them\n",
			  io.err);
		mikey_btn_disable(spec);
		goto out;
	}
	if (!present)
		WRITE_ONCE(spec->mikey_glitch, jiffies);
	ok = present && time_after(jiffies, spec->mikey_btn_since +
				   msecs_to_jiffies(MBA42_BTN_SETTLE_MS)) &&
	     time_after(jiffies, spec->mikey_glitch +
			msecs_to_jiffies(MBA42_BTN_SETTLE_MS));
	codec_dbg(codec, "Mikey: button event 0x%x, plug %d%s\n", ev,
		  present, ok ? "" : ", ignored");
	tone = spec->mikey_key == SND_JACK_BTN_2 ||
	       spec->mikey_key == SND_JACK_BTN_3;
	if (ev & 0x40) {
		spec->mikey_r8 &= ~0x80;
		spec->mikey_key = ok ? SND_JACK_BTN_0 : 0;
	}
	if (ev & 0x02)
		spec->mikey_key = ok ? SND_JACK_BTN_2 : 0;
	else if (ev & 0x01)
		spec->mikey_key = ok ? SND_JACK_BTN_3 : 0;
	if (ev & 0x80)
		spec->mikey_r8 |= 0x80;
	if (ev & 0xc0)
		cd_wr(&io, 8, spec->mikey_r8);
	if (ok && (ev & 0x90)) {
		/* the HP jack often reports an unplug before P1IL does */
		snd_hda_power_up(codec);
		ok = snd_hda_jack_detect(codec, spec->gen.autocfg.hp_pins[0]);
		snd_hda_power_down(codec);
	}
	if ((ev & 0x80 && spec->mikey_key == SND_JACK_BTN_0) ||
	    (ev & 0x10 && tone)) {
		/* released: report once the plug is known to be still in */
		WRITE_ONCE(spec->mikey_report, ok ? spec->mikey_key : 0);
		spec->mikey_key = 0;
		if (ok)
			mod_delayed_work(system_wq, &spec->mikey_key_work,
					 msecs_to_jiffies(MBA42_KEY_CONFIRM_MS));
	} else if (ev & 0x10) {
		/* a tone release without a tone press: the plug moved */
		WRITE_ONCE(spec->mikey_report, 0);
		spec->mikey_key = 0;
		cancel_delayed_work(&spec->mikey_key_work);
	}
	if (!ok)
		spec->mikey_key = 0;
out:
	if (io.adap)
		i2c_put_adapter(io.adap);
	acpi_finish_gpe(NULL, spec->mikey_gpe);
	mutex_unlock(&spec->mikey_lock);
}

/* called with mikey_lock held, once a headset with a mic is identified */
static void mikey_btn_enable(struct cs_spec *spec, struct mikey_io *io,
			     bool remote)
{
	struct hda_codec *codec = spec->codec;
	unsigned long long gpe;

	if (!spec->mikey_gpe_installed) {
		acpi_status st;

		st = acpi_evaluate_integer(spec->mikey_handle, "H1IN", NULL,
					   &gpe);
		if (ACPI_SUCCESS(st))
			st = acpi_install_gpe_handler(NULL, gpe,
						      ACPI_GPE_LEVEL_TRIGGERED,
						      cs420x_mba42_gpe_handler,
						      spec);
		if (ACPI_FAILURE(st)) {
			codec_warn(codec, "Mikey: cannot handle the headset buttons\n");
			return;
		}
		spec->mikey_gpe = gpe;
		spec->mikey_gpe_installed = true;
	}
	/* clear the pending events, then unmask the buttons */
	cd_rd(io, 0x0d);
	cd_rd(io, 0x0e);
	spec->mikey_r8 = remote ? 0xa0 : 0xbf;
	spec->mikey_key = 0;
	WRITE_ONCE(spec->mikey_report, 0);
	spec->mikey_btn_since = jiffies;
	WRITE_ONCE(spec->mikey_glitch,
		   jiffies - msecs_to_jiffies(MBA42_BTN_SETTLE_MS));
	cd_wr(io, 8, spec->mikey_r8);
	cd_wr(io, 9, 0xff);
	acpi_execute_simple_method(spec->mikey_handle, "H1IP", 0);
	if (io->err || ACPI_FAILURE(acpi_enable_gpe(NULL, spec->mikey_gpe)))
		return;
	WRITE_ONCE(spec->mikey_btn_on, true);
}

static void mikey_off(struct cs_spec *spec, struct mikey_io *io)
{
	mikey_btn_disable(spec);
	if (io->adap)
		mikey_detect_mode(io, 0);
	spec->mikey_in_reset = !mikey_acpi_h1en(spec, false);
	spec->mikey_on = false;
}

/*
 * Report the headset mic through a jack on the vendor widget, which has
 * no presence sense of its own, name pin 0x0d "Internal Mic", and let
 * userspace pick the input with the "Input Source" control.
 *
 * As a "Headset Mic" jack (headset_jack=1), userspace offers both inputs
 * while a headset is plugged, and desktops ask at each plug whether it is
 * a headset. As a "Mic" jack (headset_jack=0), the internal mic becomes
 * unavailable while the headset mic is there, as on machines with a
 * separate mic jack, and the inputs switch without asking.
 *
 * As a "Headset Mic" jack, it goes on as soon as the HP jack is plugged
 * and off if no headset mic is found: when desktops ask, the headset mic
 * input must already exist, or their answer is overridden once it
 * appears. As a "Mic" jack, it only goes on once the headset mic is
 * found, so that plain headphones do not make the inputs switch back and
 * forth.
 */
static bool headset_jack;
module_param(headset_jack, bool, 0444);
MODULE_PARM_DESC(headset_jack,
		 "MacBookAir4,2: report the headset mic as a headset (desktops ask at each plug, both inputs selectable) or, if off, as a mic (inputs switch automatically)");

static void cs420x_mba42_jack_apply(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	struct hda_jack_tbl *jack;

	jack = snd_hda_jack_tbl_get(codec, CS420X_VENDOR_NID);
	if (!jack)
		return;
	jack->pin_sense = spec->mikey_jack ? AC_PINSENSE_PRESENCE : 0;
	jack->jack_dirty = 0;
}

static void cs420x_mba42_select_mic(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	unsigned int coef;
	bool hs = spec->mikey_mic && spec->mikey_want_hs;

	coef = cs_vendor_coef_get(codec, IDX_ADC_CFG) & ~MBA42_ADC_SEL_MASK;
	coef |= hs ? MBA42_ADC_SEL_HEADSET : MBA42_ADC_SEL_INTERNAL;
	cs_vendor_coef_set(codec, IDX_ADC_CFG, coef);

	/*
	 * The headset mic is about 25 dB quieter than needed at the pin's
	 * 0 dB boost. Its boost is the "Internal Mic Boost" amp, which
	 * userspace does not touch while the headset mic is in use: raise
	 * it for the headset mic and give the internal mic its value back.
	 */
	if (hs == spec->mikey_hs_sel)
		return;
	spec->mikey_hs_sel = hs;
	if (hs) {
		spec->mikey_boost = snd_hda_codec_amp_read(codec, MBA42_MIC_PIN,
							   0, HDA_INPUT, 0) &
				    HDA_AMP_VOLMASK;
		snd_hda_codec_amp_stereo(codec, MBA42_MIC_PIN, HDA_INPUT, 0,
					 HDA_AMP_VOLMASK, MBA42_HSMIC_BOOST);
	} else {
		snd_hda_codec_amp_stereo(codec, MBA42_MIC_PIN, HDA_INPUT, 0,
					 HDA_AMP_VOLMASK, spec->mikey_boost);
	}
}

/* named as the jack, so that userspace pairs them */
static const char * const cs420x_mba42_sources[2][2] = {
	{ "Internal Mic", "Mic" },
	{ "Internal Mic", "Headset Mic" },
};

static int cs420x_mba42_src_info(struct snd_kcontrol *kcontrol,
				 struct snd_ctl_elem_info *uinfo)
{
	return snd_ctl_enum_info(uinfo, 1, 2,
				 cs420x_mba42_sources[headset_jack]);
}

static int cs420x_mba42_src_get(struct snd_kcontrol *kcontrol,
				struct snd_ctl_elem_value *ucontrol)
{
	struct hda_codec *codec = snd_kcontrol_chip(kcontrol);
	struct cs_spec *spec = codec->spec;

	ucontrol->value.enumerated.item[0] = spec->mikey_want_hs;
	return 0;
}

static int cs420x_mba42_src_put(struct snd_kcontrol *kcontrol,
				struct snd_ctl_elem_value *ucontrol)
{
	struct hda_codec *codec = snd_kcontrol_chip(kcontrol);
	struct cs_spec *spec = codec->spec;
	unsigned int item = ucontrol->value.enumerated.item[0];
	bool changed;

	if (item > 1)
		return -EINVAL;
	mutex_lock(&spec->mikey_lock);
	changed = item != spec->mikey_want_hs;
	if (changed) {
		spec->mikey_want_hs = item;
		snd_hda_power_up(codec);
		cs420x_mba42_select_mic(codec);
		snd_hda_power_down(codec);
	}
	mutex_unlock(&spec->mikey_lock);
	return changed;
}

static const struct snd_kcontrol_new cs420x_mba42_src_ctl = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Input Source",
	.info = cs420x_mba42_src_info,
	.get = cs420x_mba42_src_get,
	.put = cs420x_mba42_src_put,
};

static void cs420x_mba42_mikey_work(struct work_struct *work)
{
	struct cs_spec *spec = container_of(to_delayed_work(work),
					    struct cs_spec, mikey_work);
	struct hda_codec *codec = spec->codec;
	hda_nid_t hp_pin = spec->gen.autocfg.hp_pins[0];
	struct mikey_io io = { };
	bool hp, retry = false;
	int ret;

	if (!spec->mikey_handle)
		return;
	snd_hda_power_up(codec);
	hp = snd_hda_jack_detect(codec, hp_pin);
	snd_hda_power_down(codec);

	mutex_lock(&spec->mikey_lock);
	io.adap = mikey_get_adapter(spec);
	if (!io.adap) {
		/* i2c-i801 not loaded yet: try again for a while */
		if (!hp) {
			spec->mikey_adap_tries = 0;
			if (spec->mikey_on)
				mikey_off(spec, &io);
		} else if (++spec->mikey_adap_tries < 15) {
			retry = true;
		} else {
			codec_warn(codec, "Mikey: no SMBus adapter, headset mic unavailable\n");
		}
		goto update;
	}
	spec->mikey_adap_tries = 0;
	if (spec->mikey_redo) {
		spec->mikey_redo = false;
		spec->mikey_on = false;
	}
	/* still identified? (the chip may have been reset meanwhile) */
	if (hp && spec->mikey_on && !(cd_rd(&io, 0x0b) & 0x03)) {
		io.err = 0;
		spec->mikey_on = false;
	}
	if (hp && !spec->mikey_on) {
		mikey_btn_disable(spec);
		ret = mikey_identify(spec, &io);
		if (ret < 0)
			codec_warn(codec, "Mikey: headset identification failed (%d)\n",
				   ret);
		spec->mikey_on = ret >= MIKEY_MIC;
		if (spec->mikey_on)
			mikey_btn_enable(spec, &io, ret == MIKEY_REMOTE);
		/*
		 * The identification fails when it runs while the plug is
		 * still moving or makes a poor contact: try again, as the
		 * macOS driver does, unless these are plain headphones.
		 */
		if (ret <= MIKEY_NONE && ++spec->mikey_tries < 3) {
			codec_dbg(codec, "Mikey: no headset mic, retrying\n");
			retry = true;
		} else {
			spec->mikey_tries = 0;
			codec_info(codec, "headset mic %s\n",
				   spec->mikey_on ? "found" :
				   ret == MIKEY_HEADPHONES ?
				   "not found (headphones)" : "not found");
		}
	} else if (!hp && spec->mikey_on) {
		mikey_off(spec, &io);
		codec_dbg(codec, "headset unplugged\n");
	}
	i2c_put_adapter(io.adap);
update:
	if (!hp)
		spec->mikey_tries = 0;
	if (retry)
		mod_delayed_work(system_wq, &spec->mikey_work,
				 msecs_to_jiffies(hp && io.adap ? 300 : 2000));
	snd_hda_power_up(codec);
	spec->mikey_mic = hp && spec->mikey_on;
	/* with headset_jack, on from the plug until no mic was found */
	spec->mikey_jack = spec->mikey_mic || (headset_jack && hp && retry);
	cs420x_mba42_select_mic(codec);
	cs420x_mba42_jack_apply(codec);
	snd_hda_jack_report_sync(codec);
	snd_hda_power_down(codec);
	mutex_unlock(&spec->mikey_lock);
}

static void cs420x_mba42_hp_jack_cb(struct hda_codec *codec,
				    struct hda_jack_callback *cb)
{
	struct cs_spec *spec = codec->spec;
	bool hp = snd_hda_jack_detect(codec, spec->gen.autocfg.hp_pins[0]);

	/* reported by the jack sync that follows this callback */
	if (headset_jack || !hp) {
		spec->mikey_jack = hp;
		cs420x_mba42_jack_apply(codec);
	}

	mod_delayed_work(system_wq, &spec->mikey_work, msecs_to_jiffies(300));
}

/*
 * Put the chip in reset. On system sleep the SMBus controller may already
 * be suspended: then only use the ACPI reset (@smbus false).
 */
static void cs420x_mba42_mikey_stop(struct hda_codec *codec, bool smbus)
{
	struct cs_spec *spec = codec->spec;
	struct mikey_io io = { };

	mutex_lock(&spec->mikey_lock);
	if (spec->mikey_on) {
		if (smbus)
			io.adap = mikey_get_adapter(spec);
		mikey_off(spec, &io);
		if (io.adap)
			i2c_put_adapter(io.adap);
	}
	mutex_unlock(&spec->mikey_lock);
}

static void cs_automute(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;

	snd_hda_gen_update_outputs(codec);

	if (spec->gpio_eapd_hp || spec->gpio_eapd_speaker) {
		if (spec->gen.automute_speaker)
			spec->gpio_data = spec->gen.hp_jack_present ?
				spec->gpio_eapd_hp : spec->gpio_eapd_speaker;
		else
			spec->gpio_data =
				spec->gpio_eapd_hp | spec->gpio_eapd_speaker;
		spec->gpio_data |= spec->gpio_always_on;
		snd_hda_codec_write(codec, 0x01, 0,
				    AC_VERB_SET_GPIO_DATA, spec->gpio_data);
	}
}

static bool is_active_pin(struct hda_codec *codec, hda_nid_t nid)
{
	unsigned int val;

	val = snd_hda_codec_get_pincfg(codec, nid);
	return (get_defcfg_connect(val) != AC_JACK_PORT_NONE);
}

static void init_input_coef(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	unsigned int coef;

	/* CS420x has multiple ADC, CS421x has single ADC */
	if (spec->vendor_nid == CS420X_VENDOR_NID) {
		coef = cs_vendor_coef_get(codec, IDX_BEEP_CFG);
		if (is_active_pin(codec, CS_DMIC2_PIN_NID))
			coef |= 1 << 4; /* DMIC2 2 chan on, GPIO1 off */
		if (is_active_pin(codec, CS_DMIC1_PIN_NID))
			coef |= 1 << 3; /* DMIC1 2 chan on, GPIO0 off
					 * No effect if SPDIF_OUT2 is
					 * selected in IDX_SPDIF_CTL.
					 */

		cs_vendor_coef_set(codec, IDX_BEEP_CFG, coef);
	}
}

static const struct hda_verb cs_coef_init_verbs[] = {
	{0x11, AC_VERB_SET_PROC_STATE, 1},
	{0x11, AC_VERB_SET_COEF_INDEX, IDX_DAC_CFG},
	{0x11, AC_VERB_SET_PROC_COEF,
	 (0x002a /* DAC1/2/3 SZCMode Soft Ramp */
	  | 0x0040 /* Mute DACs on FIFO error */
	  | 0x1000 /* Enable DACs High Pass Filter */
	  | 0x0400 /* Disable Coefficient Auto increment */
	  )},
	/* ADC1/2 - Digital and Analog Soft Ramp */
	{0x11, AC_VERB_SET_COEF_INDEX, IDX_ADC_CFG},
	{0x11, AC_VERB_SET_PROC_COEF, 0x000a},
	/* Beep */
	{0x11, AC_VERB_SET_COEF_INDEX, IDX_BEEP_CFG},
	{0x11, AC_VERB_SET_PROC_COEF, 0x0007}, /* Enable Beep thru DAC1/2/3 */

	{} /* terminator */
};

static const struct hda_verb cs4208_coef_init_verbs[] = {
	{0x01, AC_VERB_SET_POWER_STATE, 0x00}, /* AFG: D0 */
	{0x24, AC_VERB_SET_PROC_STATE, 0x01},  /* VPW: processing on */
	{0x24, AC_VERB_SET_COEF_INDEX, 0x0033},
	{0x24, AC_VERB_SET_PROC_COEF, 0x0001}, /* A1 ICS */
	{0x24, AC_VERB_SET_COEF_INDEX, 0x0034},
	{0x24, AC_VERB_SET_PROC_COEF, 0x1C01}, /* A1 Enable, A Thresh = 300mV */
	{} /* terminator */
};

/* Errata: CS4207 rev C0/C1/C2 Silicon
 *
 * http://www.cirrus.com/en/pubs/errata/ER880C3.pdf
 *
 * 6. At high temperature (TA > +85°C), the digital supply current (IVD)
 * may be excessive (up to an additional 200 μA), which is most easily
 * observed while the part is being held in reset (RESET# active low).
 *
 * Root Cause: At initial powerup of the device, the logic that drives
 * the clock and write enable to the S/PDIF SRC RAMs is not properly
 * initialized.
 * Certain random patterns will cause a steady leakage current in those
 * RAM cells. The issue will resolve once the SRCs are used (turned on).
 *
 * Workaround: The following verb sequence briefly turns on the S/PDIF SRC
 * blocks, which will alleviate the issue.
 */

static const struct hda_verb cs_errata_init_verbs[] = {
	{0x01, AC_VERB_SET_POWER_STATE, 0x00}, /* AFG: D0 */
	{0x11, AC_VERB_SET_PROC_STATE, 0x01},  /* VPW: processing on */

	{0x11, AC_VERB_SET_COEF_INDEX, 0x0008},
	{0x11, AC_VERB_SET_PROC_COEF, 0x9999},
	{0x11, AC_VERB_SET_COEF_INDEX, 0x0017},
	{0x11, AC_VERB_SET_PROC_COEF, 0xa412},
	{0x11, AC_VERB_SET_COEF_INDEX, 0x0001},
	{0x11, AC_VERB_SET_PROC_COEF, 0x0009},

	{0x07, AC_VERB_SET_POWER_STATE, 0x00}, /* S/PDIF Rx: D0 */
	{0x08, AC_VERB_SET_POWER_STATE, 0x00}, /* S/PDIF Tx: D0 */

	{0x11, AC_VERB_SET_COEF_INDEX, 0x0017},
	{0x11, AC_VERB_SET_PROC_COEF, 0x2412},
	{0x11, AC_VERB_SET_COEF_INDEX, 0x0008},
	{0x11, AC_VERB_SET_PROC_COEF, 0x0000},
	{0x11, AC_VERB_SET_COEF_INDEX, 0x0001},
	{0x11, AC_VERB_SET_PROC_COEF, 0x0008},
	{0x11, AC_VERB_SET_PROC_STATE, 0x00},
	{} /* terminator */
};

/* SPDIF setup */
static void init_digital_coef(struct hda_codec *codec)
{
	unsigned int coef;

	coef = 0x0002; /* SRC_MUTE soft-mute on SPDIF (if no lock) */
	coef |= 0x0008; /* Replace with mute on error */
	if (is_active_pin(codec, CS_DIG_OUT2_PIN_NID))
		coef |= 0x4000; /* RX to TX1 or TX2 Loopthru / SPDIF2
				 * SPDIF_OUT2 is shared with GPIO1 and
				 * DMIC_SDA2.
				 */
	cs_vendor_coef_set(codec, IDX_SPDIF_CTL, coef);
}

static int cs_init(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;

	if (spec->vendor_nid == CS420X_VENDOR_NID) {
		/* init_verb sequence for C0/C1/C2 errata*/
		snd_hda_sequence_write(codec, cs_errata_init_verbs);
		snd_hda_sequence_write(codec, cs_coef_init_verbs);
		if (spec->mba42_hsmic) {
			/* cs_coef_init_verbs reset the input selection */
			cs420x_mba42_select_mic(codec);
			cs420x_mba42_jack_apply(codec);
			/*
			 * After a system sleep cs_suspend() may not have run
			 * (direct-complete of a runtime-suspended codec): check
			 * that the chip is still identified on every resume.
			 */
			if (spec->mikey_handle &&
			    (spec->mikey_redo || READ_ONCE(spec->mikey_on)))
				mod_delayed_work(system_wq, &spec->mikey_work,
						 msecs_to_jiffies(500));
		}
	} else if (spec->vendor_nid == CS4208_VENDOR_NID) {
		snd_hda_sequence_write(codec, cs4208_coef_init_verbs);
		/* enable the headset mic path of the combo jack */
		if (spec->mba6_hsmic) {
			cs_vendor_coef_set(codec, 0x1a, 0xa6);
			/*
			 * Keep the last probed state across resume and
			 * re-probe once the HP jack state is known.
			 */
			cs4208_mba6_hsmic_apply(codec);
			cs4208_mba6_hp_resume_hold(codec);
			spec->hsmic_hp_last = -1;
		}
	}

	snd_hda_gen_init(codec);

	if (spec->mba6_hsmic) {
		hda_nid_t hp_pin = spec->gen.autocfg.hp_pins[0];

		if (spec->hp_cached < 0 && hp_pin)
			spec->hp_cached = snd_hda_jack_detect(codec, hp_pin);
		cs4208_mba6_hsmic_update(codec);
	}

	if (spec->gpio_mask) {
		spec->gpio_data |= spec->gpio_always_on;
		snd_hda_codec_write(codec, 0x01, 0, AC_VERB_SET_GPIO_MASK,
				    spec->gpio_mask);
		snd_hda_codec_write(codec, 0x01, 0, AC_VERB_SET_GPIO_DIRECTION,
				    spec->gpio_dir);
		snd_hda_codec_write(codec, 0x01, 0, AC_VERB_SET_GPIO_DATA,
				    spec->gpio_data);
	}

	if (spec->vendor_nid == CS420X_VENDOR_NID) {
		init_input_coef(codec);
		init_digital_coef(codec);
	}

	return 0;
}

static int cs_build_controls(struct hda_codec *codec)
{
	int err;

	err = snd_hda_gen_build_controls(codec);
	if (err < 0)
		return err;
	snd_hda_apply_fixup(codec, HDA_FIXUP_ACT_BUILD);
	return 0;
}

static int cs_parse_auto_config(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	int err;
	int i;

	err = snd_hda_parse_pin_defcfg(codec, &spec->gen.autocfg, NULL, 0);
	if (err < 0)
		return err;

	err = snd_hda_gen_parse_auto_config(codec, &spec->gen.autocfg);
	if (err < 0)
		return err;

	/* keep the ADCs powered up when it's dynamically switchable */
	if (spec->gen.dyn_adc_switch) {
		unsigned int done = 0;

		for (i = 0; i < spec->gen.input_mux.num_items; i++) {
			int idx = spec->gen.dyn_adc_idx[i];

			if (done & (1 << idx))
				continue;
			snd_hda_gen_fix_pin_power(codec,
						  spec->gen.adc_nids[idx]);
			done |= 1 << idx;
		}
	}

	return 0;
}

static const struct hda_model_fixup cs420x_models[] = {
	{ .id = CS420X_MBP53, .name = "mbp53" },
	{ .id = CS420X_MBP55, .name = "mbp55" },
	{ .id = CS420X_IMAC27, .name = "imac27" },
	{ .id = CS420X_IMAC27_122, .name = "imac27_122" },
	{ .id = CS420X_APPLE, .name = "apple" },
	{ .id = CS420X_MBP101, .name = "mbp101" },
	{ .id = CS420X_MBP81, .name = "mbp81" },
	{ .id = CS420X_MBA42, .name = "mba42" },
	{}
};

static const struct hda_quirk cs420x_fixup_tbl[] = {
	SND_PCI_QUIRK(0x10de, 0x0ac0, "MacBookPro 5,3", CS420X_MBP53),
	SND_PCI_QUIRK(0x10de, 0x0d94, "MacBookAir 3,1(2)", CS420X_MBP55),
	SND_PCI_QUIRK(0x10de, 0xcb79, "MacBookPro 5,5", CS420X_MBP55),
	SND_PCI_QUIRK(0x10de, 0xcb89, "MacBookPro 7,1", CS420X_MBP55),
	/* this conflicts with too many other models */
	/*SND_PCI_QUIRK(0x8086, 0x7270, "IMac 27 Inch", CS420X_IMAC27),*/

	/* codec SSID */
	SND_PCI_QUIRK(0x106b, 0x0600, "iMac 14,1", CS420X_IMAC27_122),
	SND_PCI_QUIRK(0x106b, 0x0900, "iMac 12,1", CS420X_IMAC27_122),
	SND_PCI_QUIRK(0x106b, 0x1c00, "MacBookPro 8,1", CS420X_MBP81),
	SND_PCI_QUIRK(0x106b, 0x2000, "iMac 12,2", CS420X_IMAC27_122),
	SND_PCI_QUIRK(0x106b, 0x2800, "MacBookPro 10,1", CS420X_MBP101),
	SND_PCI_QUIRK(0x106b, 0x5600, "MacBookAir 5,2", CS420X_MBP81),
	SND_PCI_QUIRK(0x106b, 0x5b00, "MacBookAir 4,2", CS420X_MBA42),
	SND_PCI_QUIRK_VENDOR(0x106b, "Apple", CS420X_APPLE),
	{} /* terminator */
};

static const struct hda_pintbl mbp53_pincfgs[] = {
	{ 0x09, 0x012b4050 },
	{ 0x0a, 0x90100141 },
	{ 0x0b, 0x90100140 },
	{ 0x0c, 0x018b3020 },
	{ 0x0d, 0x90a00110 },
	{ 0x0e, 0x400000f0 },
	{ 0x0f, 0x01cbe030 },
	{ 0x10, 0x014be060 },
	{ 0x12, 0x400000f0 },
	{ 0x15, 0x400000f0 },
	{} /* terminator */
};

static const struct hda_pintbl mbp55_pincfgs[] = {
	{ 0x09, 0x012b4030 },
	{ 0x0a, 0x90100121 },
	{ 0x0b, 0x90100120 },
	{ 0x0c, 0x400000f0 },
	{ 0x0d, 0x90a00110 },
	{ 0x0e, 0x400000f0 },
	{ 0x0f, 0x400000f0 },
	{ 0x10, 0x014be040 },
	{ 0x12, 0x400000f0 },
	{ 0x15, 0x400000f0 },
	{} /* terminator */
};

static const struct hda_pintbl imac27_pincfgs[] = {
	{ 0x09, 0x012b4050 },
	{ 0x0a, 0x90100140 },
	{ 0x0b, 0x90100142 },
	{ 0x0c, 0x018b3020 },
	{ 0x0d, 0x90a00110 },
	{ 0x0e, 0x400000f0 },
	{ 0x0f, 0x01cbe030 },
	{ 0x10, 0x014be060 },
	{ 0x12, 0x01ab9070 },
	{ 0x15, 0x400000f0 },
	{} /* terminator */
};

static const struct hda_pintbl mbp101_pincfgs[] = {
	{ 0x0d, 0x40ab90f0 },
	{ 0x0e, 0x90a600f0 },
	{ 0x12, 0x50a600f0 },
	{} /* terminator */
};

static const struct hda_pintbl mba42_pincfgs[] = {
	{ 0x09, 0x012b4030 }, /* HP */
	{ 0x0a, 0x400000f0 },
	{ 0x0b, 0x90100120 }, /* speaker */
	{ 0x0c, 0x400000f0 },
	{ 0x0d, 0x90a00110 }, /* mic */
	{ 0x0e, 0x400000f0 },
	{ 0x0f, 0x400000f0 },
	{ 0x10, 0x400000f0 },
	{ 0x12, 0x400000f0 },
	{ 0x15, 0x400000f0 },
	{} /* terminator */
};

static const struct hda_pintbl mba6_pincfgs[] = {
	{ 0x10, 0x032120f0 }, /* HP */
	{ 0x11, 0x500000f0 },
	{ 0x12, 0x90100010 }, /* Speaker */
	{ 0x13, 0x500000f0 },
	{ 0x14, 0x500000f0 },
	{ 0x15, 0x770000f0 },
	{ 0x16, 0x770000f0 },
	{ 0x17, 0x430000f0 },
	{ 0x18, 0x43ab9030 }, /* Mic */
	{ 0x19, 0x770000f0 },
	{ 0x1a, 0x770000f0 },
	{ 0x1b, 0x770000f0 },
	{ 0x1c, 0x90a00090 },
	{ 0x1d, 0x500000f0 },
	{ 0x1e, 0x500000f0 },
	{ 0x1f, 0x500000f0 },
	{ 0x20, 0x500000f0 },
	{ 0x21, 0x430000f0 },
	{ 0x22, 0x430000f0 },
	{} /* terminator */
};

/*
 * MacBookAir4,2: headset mic, see cs420x_mba42_mikey_work(). Without the
 * MKY0 ACPI device only the internal mic is selected.
 */
static void cs420x_fixup_mba42_hsmic(struct hda_codec *codec,
				     const struct hda_fixup *fix, int action)
{
	struct cs_spec *spec = codec->spec;
	hda_nid_t hp_pin;

	if (action == HDA_FIXUP_ACT_PRE_PROBE) {
		spec->mba42_hsmic = true;
		spec->codec = codec;
		INIT_DELAYED_WORK(&spec->mikey_work, cs420x_mba42_mikey_work);
		INIT_WORK(&spec->mikey_btn_work, cs420x_mba42_btn_work);
		INIT_DELAYED_WORK(&spec->mikey_key_work, cs420x_mba42_key_work);
		mutex_init(&spec->mikey_lock);
		if (ACPI_FAILURE(acpi_get_handle(NULL, MBA42_MIKEY_PATH,
						 &spec->mikey_handle)))
			spec->mikey_handle = NULL;
		/* the first cs_init() identifies a plugged headset */
		spec->mikey_redo = !!spec->mikey_handle;
		spec->mikey_want_hs = true; /* until userspace picks one */
		if (spec->mikey_handle)
			codec->force_pin_prefix = 1; /* "Internal Mic" */
		return;
	}
	if (!spec->mikey_handle)
		return;
	if (action == HDA_FIXUP_ACT_BUILD) {
		snd_hda_jack_add_kctl(codec, CS420X_VENDOR_NID,
				      cs420x_mba42_sources[headset_jack][1],
				      false, SND_JACK_MICROPHONE, NULL);
		cs420x_mba42_jack_apply(codec);
		if (snd_hda_ctl_add(codec, 0,
				    snd_ctl_new1(&cs420x_mba42_src_ctl, codec)))
			codec_warn(codec, "cannot add the input source control\n");
		/* the button keys belong to the headphone jack input */
		hp_pin = spec->gen.autocfg.hp_pins[0];
		if (!hp_pin || snd_hda_jack_bind_keymap(codec, CS420X_VENDOR_NID,
							cs420x_mba42_btn_keymap,
							hp_pin))
			codec_warn(codec, "cannot report the headset buttons\n");
		return;
	}
	if (action != HDA_FIXUP_ACT_PROBE)
		return;
	hp_pin = spec->gen.autocfg.hp_pins[0];
	if (!hp_pin)
		return;
	snd_hda_jack_detect_enable_callback(codec, hp_pin,
					    cs420x_mba42_hp_jack_cb);
}

static void cs420x_fixup_gpio_13(struct hda_codec *codec,
				 const struct hda_fixup *fix, int action)
{
	if (action == HDA_FIXUP_ACT_PRE_PROBE) {
		struct cs_spec *spec = codec->spec;

		spec->gpio_eapd_hp = 2; /* GPIO1 = headphones */
		spec->gpio_eapd_speaker = 8; /* GPIO3 = speakers */
		spec->gpio_mask = spec->gpio_dir =
			spec->gpio_eapd_hp | spec->gpio_eapd_speaker;
	}
}

static void cs420x_fixup_gpio_23(struct hda_codec *codec,
				 const struct hda_fixup *fix, int action)
{
	if (action == HDA_FIXUP_ACT_PRE_PROBE) {
		struct cs_spec *spec = codec->spec;

		spec->gpio_eapd_hp = 4; /* GPIO2 = headphones */
		spec->gpio_eapd_speaker = 8; /* GPIO3 = speakers */
		spec->gpio_mask = spec->gpio_dir =
			spec->gpio_eapd_hp | spec->gpio_eapd_speaker;
	}
}

static const struct hda_fixup cs420x_fixups[] = {
	[CS420X_MBP53] = {
		.type = HDA_FIXUP_PINS,
		.v.pins = mbp53_pincfgs,
		.chained = true,
		.chain_id = CS420X_APPLE,
	},
	[CS420X_MBP55] = {
		.type = HDA_FIXUP_PINS,
		.v.pins = mbp55_pincfgs,
		.chained = true,
		.chain_id = CS420X_GPIO_13,
	},
	[CS420X_IMAC27] = {
		.type = HDA_FIXUP_PINS,
		.v.pins = imac27_pincfgs,
		.chained = true,
		.chain_id = CS420X_GPIO_13,
	},
	[CS420X_GPIO_13] = {
		.type = HDA_FIXUP_FUNC,
		.v.func = cs420x_fixup_gpio_13,
	},
	[CS420X_GPIO_23] = {
		.type = HDA_FIXUP_FUNC,
		.v.func = cs420x_fixup_gpio_23,
	},
	[CS420X_MBP101] = {
		.type = HDA_FIXUP_PINS,
		.v.pins = mbp101_pincfgs,
		.chained = true,
		.chain_id = CS420X_GPIO_13,
	},
	[CS420X_MBP81] = {
		.type = HDA_FIXUP_VERBS,
		.v.verbs = (const struct hda_verb[]) {
			/* internal mic ADC2: right only, single ended */
			{0x11, AC_VERB_SET_COEF_INDEX, IDX_ADC_CFG},
			{0x11, AC_VERB_SET_PROC_COEF, 0x102a},
			{}
		},
		.chained = true,
		.chain_id = CS420X_GPIO_13,
	},
	[CS420X_MBA42] = {
		.type = HDA_FIXUP_PINS,
		.v.pins = mba42_pincfgs,
		.chained = true,
		.chain_id = CS420X_MBA42_HSMIC,
	},
	[CS420X_MBA42_HSMIC] = {
		.type = HDA_FIXUP_FUNC,
		.v.func = cs420x_fixup_mba42_hsmic,
		.chained = true,
		.chain_id = CS420X_GPIO_13,
	},
};

static struct cs_spec *cs_alloc_spec(struct hda_codec *codec, int vendor_nid)
{
	struct cs_spec *spec;

	spec = kzalloc_obj(*spec);
	if (!spec)
		return NULL;
	codec->spec = spec;
	spec->vendor_nid = vendor_nid;
	codec->power_save_node = 1;
	snd_hda_gen_spec_init(&spec->gen);

	return spec;
}

static int cs420x_probe(struct hda_codec *codec)
{
	int err;

	codec->single_adc_amp = 1;

	snd_hda_pick_fixup(codec, cs420x_models, cs420x_fixup_tbl,
			   cs420x_fixups);
	snd_hda_apply_fixup(codec, HDA_FIXUP_ACT_PRE_PROBE);

	err = cs_parse_auto_config(codec);
	if (err < 0)
		return err;

	snd_hda_apply_fixup(codec, HDA_FIXUP_ACT_PROBE);

	return 0;
}

/*
 * CS4208 support:
 * Its layout is no longer compatible with CS4206/CS4207
 */
enum {
	CS4208_MAC_AUTO,
	CS4208_MBA6,
	CS4208_MBP11,
	CS4208_MACMINI,
	CS4208_GPIO0,
	CS4208_MBA6_HSMIC,
};

static const struct hda_model_fixup cs4208_models[] = {
	{ .id = CS4208_GPIO0, .name = "gpio0" },
	{ .id = CS4208_MBA6, .name = "mba6" },
	{ .id = CS4208_MBP11, .name = "mbp11" },
	{ .id = CS4208_MACMINI, .name = "macmini" },
	{}
};

static const struct hda_quirk cs4208_fixup_tbl[] = {
	SND_PCI_QUIRK_VENDOR(0x106b, "Apple", CS4208_MAC_AUTO),
	{} /* terminator */
};

/* codec SSID matching */
static const struct hda_quirk cs4208_mac_fixup_tbl[] = {
	SND_PCI_QUIRK(0x106b, 0x5e00, "MacBookPro 11,2", CS4208_MBP11),
	SND_PCI_QUIRK(0x106b, 0x6c00, "MacMini 7,1", CS4208_MACMINI),
	SND_PCI_QUIRK(0x106b, 0x7100, "MacBookAir 6,1", CS4208_MBA6),
	SND_PCI_QUIRK(0x106b, 0x7200, "MacBookAir 6,2", CS4208_MBA6),
	SND_PCI_QUIRK(0x106b, 0x7800, "MacPro 6,1", CS4208_MACMINI),
	SND_PCI_QUIRK(0x106b, 0x7b00, "MacBookPro 12,1", CS4208_MBP11),
	{} /* terminator */
};

static void cs4208_fixup_gpio0(struct hda_codec *codec,
			       const struct hda_fixup *fix, int action)
{
	if (action == HDA_FIXUP_ACT_PRE_PROBE) {
		struct cs_spec *spec = codec->spec;

		spec->gpio_eapd_hp = 0;
		spec->gpio_eapd_speaker = 1;
		spec->gpio_mask = spec->gpio_dir =
			spec->gpio_eapd_hp | spec->gpio_eapd_speaker;
	}
}

/*
 * MacBookAir6,1/6,2: headset mic on the combo jack (pin 0x18).
 *
 * The mic line is only connected when GPIO4 is driven high and vendor
 * coefficient 0x1a is set to 0xa6, as the macOS driver does for a CTIA
 * headset; without both, pin 0x18 records nothing but the ADC noise floor.
 * The pin does not report presence; it is probed when the HP jack is
 * plugged, see cs4208_mba6_hsmic_probe().
 */
static void cs4208_fixup_mba6_hsmic(struct hda_codec *codec,
				    const struct hda_fixup *fix, int action)
{
	static const struct hda_pintbl pincfgs[] = {
		{ 0x18, 0x03ab9030 }, /* headset mic jack */
		{ }
	};
	struct cs_spec *spec = codec->spec;
	hda_nid_t hp_pin;

	if (action == HDA_FIXUP_ACT_BUILD) {
		/* the button keys belong to the headphone jack input */
		hp_pin = spec->gen.autocfg.hp_pins[0];
		if (!hp_pin || snd_hda_jack_bind_keymap(codec, CS4208_VENDOR_NID,
							cs4208_mba6_btn_keymap,
							hp_pin))
			snd_hda_jack_add_kctl(codec, CS4208_VENDOR_NID,
					      "Headset Jack", false,
					      SND_JACK_HEADSET,
					      cs4208_mba6_btn_keymap);
		return;
	}
	if (action == HDA_FIXUP_ACT_PROBE) {
		hp_pin = spec->gen.autocfg.hp_pins[0];
		if (!hp_pin)
			return;
		snd_hda_jack_detect_enable_callback(codec, hp_pin,
						    cs4208_mba6_hp_jack_cb);
		return;
	}
	if (action != HDA_FIXUP_ACT_PRE_PROBE)
		return;

	snd_hda_apply_pincfgs(codec, pincfgs);
	spec->gpio_always_on = 0x10; /* GPIO4: headset mic switch */
	spec->gpio_mask |= spec->gpio_always_on;
	spec->gpio_dir |= spec->gpio_always_on;
	spec->gpio_data |= spec->gpio_always_on;
	spec->mba6_hsmic = true;
	spec->codec = codec;
	spec->hsmic_hp_last = -1;
	spec->btn_replug = true;
	spec->btn_settle = jiffies;
	INIT_DELAYED_WORK(&spec->hsmic_work, cs4208_mba6_hsmic_work);
	spec->hp_cached = -1;
	INIT_DELAYED_WORK(&spec->hp_verify_work, cs4208_mba6_hp_verify_work);
	if (IS_ERR(snd_hda_jack_detect_enable_callback(codec, CS4208_VENDOR_NID,
						       cs4208_mba6_btn_cb)))
		codec_warn(codec, "cannot enable the headset buttons\n");
	/*
	 * The ADC input amp is shared by all connection indices: writing the
	 * (muted) amp of an unused input mutes the selected one as well.
	 */
	codec->single_adc_amp = 1;
}

static const struct hda_fixup cs4208_fixups[];

/* remap the fixup from codec SSID and apply it */
static void cs4208_fixup_mac(struct hda_codec *codec,
			     const struct hda_fixup *fix, int action)
{
	if (action != HDA_FIXUP_ACT_PRE_PROBE)
		return;

	codec->fixup_id = HDA_FIXUP_ID_NOT_SET;
	snd_hda_pick_fixup(codec, NULL, cs4208_mac_fixup_tbl, cs4208_fixups);
	if (codec->fixup_id == HDA_FIXUP_ID_NOT_SET)
		codec->fixup_id = CS4208_GPIO0; /* default fixup */
	snd_hda_apply_fixup(codec, action);
}

/* MacMini 7,1 has the inverted jack detection */
static void cs4208_fixup_macmini(struct hda_codec *codec,
				 const struct hda_fixup *fix, int action)
{
	static const struct hda_pintbl pincfgs[] = {
		{ 0x18, 0x00ab9150 }, /* mic (audio-in) jack: disable detect */
		{ 0x21, 0x004be140 }, /* SPDIF: disable detect */
		{ }
	};

	if (action == HDA_FIXUP_ACT_PRE_PROBE) {
		/* HP pin (0x10) has an inverted detection */
		codec->inv_jack_detect = 1;
		/* disable the bogus Mic and SPDIF jack detections */
		snd_hda_apply_pincfgs(codec, pincfgs);
	}
}

static int cs4208_spdif_sw_put(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	struct hda_codec *codec = snd_kcontrol_chip(kcontrol);
	struct cs_spec *spec = codec->spec;
	hda_nid_t pin = spec->gen.autocfg.dig_out_pins[0];
	int pinctl = ucontrol->value.integer.value[0] ? PIN_OUT : 0;

	snd_hda_set_pin_ctl_cache(codec, pin, pinctl);
	return spec->spdif_sw_put(kcontrol, ucontrol);
}

/* hook the SPDIF switch */
static void cs4208_fixup_spdif_switch(struct hda_codec *codec,
				      const struct hda_fixup *fix, int action)
{
	if (action == HDA_FIXUP_ACT_BUILD) {
		struct cs_spec *spec = codec->spec;
		struct snd_kcontrol *kctl;

		if (!spec->gen.autocfg.dig_out_pins[0])
			return;
		kctl = snd_hda_find_mixer_ctl(codec, "IEC958 Playback Switch");
		if (!kctl)
			return;
		spec->spdif_sw_put = kctl->put;
		kctl->put = cs4208_spdif_sw_put;
	}
}

static const struct hda_fixup cs4208_fixups[] = {
	[CS4208_MBA6] = {
		.type = HDA_FIXUP_PINS,
		.v.pins = mba6_pincfgs,
		.chained = true,
		.chain_id = CS4208_MBA6_HSMIC,
	},
	[CS4208_MBA6_HSMIC] = {
		.type = HDA_FIXUP_FUNC,
		.v.func = cs4208_fixup_mba6_hsmic,
		/* cs4208_fixup_gpio0() sets the GPIO masks; run it first */
		.chained = true,
		.chained_before = true,
		.chain_id = CS4208_GPIO0,
	},
	[CS4208_MBP11] = {
		.type = HDA_FIXUP_FUNC,
		.v.func = cs4208_fixup_spdif_switch,
		.chained = true,
		.chain_id = CS4208_GPIO0,
	},
	[CS4208_MACMINI] = {
		.type = HDA_FIXUP_FUNC,
		.v.func = cs4208_fixup_macmini,
		.chained = true,
		.chain_id = CS4208_GPIO0,
	},
	[CS4208_GPIO0] = {
		.type = HDA_FIXUP_FUNC,
		.v.func = cs4208_fixup_gpio0,
	},
	[CS4208_MAC_AUTO] = {
		.type = HDA_FIXUP_FUNC,
		.v.func = cs4208_fixup_mac,
	},
};

/* correct the 0dB offset of input pins */
static void cs4208_fix_amp_caps(struct hda_codec *codec, hda_nid_t adc)
{
	unsigned int caps;

	caps = query_amp_caps(codec, adc, HDA_INPUT);
	caps &= ~(AC_AMPCAP_OFFSET);
	caps |= 0x02;
	snd_hda_override_amp_caps(codec, adc, HDA_INPUT, caps);
}

static int cs4208_probe(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;
	int err;

	/* exclude NID 0x10 (HP) from output volumes due to different steps */
	spec->gen.out_vol_mask = 1ULL << 0x10;

	snd_hda_pick_fixup(codec, cs4208_models, cs4208_fixup_tbl,
			   cs4208_fixups);
	snd_hda_apply_fixup(codec, HDA_FIXUP_ACT_PRE_PROBE);

	snd_hda_override_wcaps(codec, 0x18,
			       get_wcaps(codec, 0x18) | AC_WCAP_STEREO);
	cs4208_fix_amp_caps(codec, 0x18);
	cs4208_fix_amp_caps(codec, 0x1b);
	cs4208_fix_amp_caps(codec, 0x1c);

	err = cs_parse_auto_config(codec);
	if (err < 0)
		return err;

	snd_hda_apply_fixup(codec, HDA_FIXUP_ACT_PROBE);

	return 0;
}

static int cs_codec_probe(struct hda_codec *codec,
			  const struct hda_device_id *id)
{
	struct cs_spec *spec;
	int err;

	spec = cs_alloc_spec(codec, id->driver_data);
	if (!spec)
		return -ENOMEM;
	spec->gen.automute_hook = cs_automute;

	if (spec->vendor_nid == CS4208_VENDOR_NID)
		err = cs4208_probe(codec);
	else
		err = cs420x_probe(codec);
	if (err < 0)
		snd_hda_gen_remove(codec);
	return err;
}

static void cs_remove(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;

	if (spec->mba6_hsmic) {
		/*
		 * Unsolicited events are still delivered while the codec is
		 * removed, and the HP jack callback queues hsmic_work:
		 * disable the works rather than cancel them, so that nothing
		 * can queue them again before spec is freed.
		 */
		disable_delayed_work_sync(&spec->hp_verify_work);
		disable_delayed_work_sync(&spec->hsmic_work);
		/* leave the coefficients as the next probe expects them */
		snd_hda_power_up(codec);
		cs4208_mba6_btn_disable(codec);
		snd_hda_power_down(codec);
	}
	if (spec->mba42_hsmic) {
		disable_delayed_work_sync(&spec->mikey_work);
		cs420x_mba42_mikey_stop(codec, true);
		if (spec->mikey_gpe_installed)
			acpi_remove_gpe_handler(NULL, spec->mikey_gpe,
						cs420x_mba42_gpe_handler);
		cancel_work_sync(&spec->mikey_btn_work);
		cancel_delayed_work_sync(&spec->mikey_key_work);
	}
	/* cs_suspend() uses the spec: no runtime suspend while it is freed */
	pm_runtime_get_noresume(hda_codec_dev(codec));
	pm_runtime_barrier(hda_codec_dev(codec));
	snd_hda_gen_remove(codec);
	pm_runtime_put_noidle(hda_codec_dev(codec));
}

static int cs_suspend(struct hda_codec *codec)
{
	struct cs_spec *spec = codec->spec;

	if (!spec) /* the driver is being removed */
		return 0;
	if (spec->mba6_hsmic) {
		/*
		 * On runtime suspend, do not wait for the works: they take a
		 * power reference by themselves. On system sleep runtime PM
		 * is disabled, so they cannot be waiting for this suspend:
		 * let them finish rather than run across the sleep, first
		 * hp_verify_work, which can queue hsmic_work.
		 */
		if (pm_runtime_enabled(hda_codec_dev(codec))) {
			cancel_delayed_work(&spec->hp_verify_work);
			cancel_delayed_work(&spec->hsmic_work);
		} else {
			cancel_delayed_work_sync(&spec->hp_verify_work);
			cancel_delayed_work_sync(&spec->hsmic_work);
		}
	}
	/*
	 * Runtime suspend of the codec does not affect the Mikey chip; on
	 * system sleep put it in reset and identify the headset again on
	 * resume, as the macOS driver does.
	 */
	if (spec->mba42_hsmic && spec->mikey_handle &&
	    !pm_runtime_enabled(hda_codec_dev(codec))) {
		cancel_delayed_work_sync(&spec->mikey_work);
		cs420x_mba42_mikey_stop(codec, false);
		cancel_work_sync(&spec->mikey_btn_work);
		cancel_delayed_work_sync(&spec->mikey_key_work);
		spec->mikey_redo = true;
	}
	return 0;
}

static const struct hda_codec_ops cs_codec_ops = {
	.probe = cs_codec_probe,
	.remove = cs_remove,
	.suspend = cs_suspend,
	.build_controls = cs_build_controls,
	.build_pcms = snd_hda_gen_build_pcms,
	.init = cs_init,
	.unsol_event = snd_hda_jack_unsol_event,
	.stream_pm = snd_hda_gen_stream_pm,
};

/*
 * driver entries
 */
static const struct hda_device_id snd_hda_id_cs420x[] = {
	HDA_CODEC_ID_MODEL(0x10134206, "CS4206", CS420X_VENDOR_NID),
	HDA_CODEC_ID_MODEL(0x10134207, "CS4207", CS420X_VENDOR_NID),
	HDA_CODEC_ID_MODEL(0x10134208, "CS4208", CS4208_VENDOR_NID),
	{} /* terminator */
};
MODULE_DEVICE_TABLE(hdaudio, snd_hda_id_cs420x);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Cirrus Logic CS420x HD-audio codec");

static struct hda_codec_driver cs420x_driver = {
	.id = snd_hda_id_cs420x,
	.ops = &cs_codec_ops,
};

module_hda_codec_driver(cs420x_driver);
