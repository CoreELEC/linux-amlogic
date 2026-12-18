// SPDX-License-Identifier: GPL-2.0
/*
 * TurboSight TBS 5530  driver
 *
 * Copyright (c) 2022 Davin <Davin@tbsdtv.com>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, version 2.
 *
 */

#include "tbs5530.h"
#include "cxd2878.h"
#include "m88rs6060.h"

#define tbs5530_READ_MSG 0
#define tbs5530_WRITE_MSG 1


struct tbs5530_state {
	struct i2c_client *i2c_client_demod;
};


/* debug */
static int dvb_usb_tbs5530_debug;
module_param_named(debug, dvb_usb_tbs5530_debug, int, 0644);
MODULE_PARM_DESC(debug, "set debugging level (1=info 2=xfer (or-able))."
							DVB_USB_DEBUG_STATUS);

DVB_DEFINE_MOD_OPT_ADAPTER_NR(adapter_nr);

static int tbs5530_op_rw(struct usb_device *dev, u8 request, u16 value,
				u16 index, u8 * data, u16 len, int flags)
{
	int ret;
	void *u8buf;

	unsigned int pipe = (flags == tbs5530_READ_MSG) ?
			usb_rcvctrlpipe(dev, 0) : usb_sndctrlpipe(dev, 0);
	u8 request_type = (flags == tbs5530_READ_MSG) ? USB_DIR_IN : USB_DIR_OUT;
	u8buf = kzalloc(len, GFP_KERNEL);
	if (!u8buf)
		return -ENOMEM;

	if (flags == tbs5530_WRITE_MSG)
		memcpy(u8buf, data, len);
	ret = usb_control_msg(dev, pipe, request, request_type | USB_TYPE_VENDOR,
				value, index , u8buf, len, 2000);

	/* never hand back bytes the device did not deliver */
	if (flags == tbs5530_READ_MSG && ret == len)
		memcpy(data, u8buf, len);
	kfree(u8buf);
	return ret;
}

/* I2C */
static int tbs5530_i2c_transfer(struct i2c_adapter *adap,
					struct i2c_msg msg[], int num)
{
	struct dvb_usb_device *d = i2c_get_adapdata(adap);
	int i = 0;
	int ret = num;
	/*
	 * The m88rs6060 firmware download writes i2c_wr_max (33) bytes per
	 * message and the bridge adds two header bytes.
	 */
	u8 buf6[35];
	u8 inbuf[35];

	if (!d)
		return -ENODEV;
	if (mutex_lock_interruptible(&d->i2c_mutex) < 0)
		return -EAGAIN;

	switch (num) {
	case 2:
		/* register write followed by a read */
		/* the bridge can only send a single register byte */
		if (msg[0].len != 1 || (msg[0].flags & I2C_M_RD) ||
		    msg[0].addr != msg[1].addr ||
		    !(msg[1].flags & I2C_M_RD) ||
		    msg[1].len < 1 || msg[1].len > sizeof(inbuf)) {
			ret = -EINVAL;
			break;
		}
		buf6[0]=msg[1].len;//lenth
		buf6[1]=msg[0].addr<<1;//demod addr
		//register
		buf6[2] = msg[0].buf[0];

		if (tbs5530_op_rw(d->udev, 0x90, 0, 0,
					buf6, 3, tbs5530_WRITE_MSG) != 3) {
			ret = -EREMOTEIO;
			break;
		}
		//msleep(5);
		if (tbs5530_op_rw(d->udev, 0x91, 0, 0,
					inbuf, buf6[0], tbs5530_READ_MSG) != buf6[0]) {
			ret = -EREMOTEIO;
			break;
		}
		memcpy(msg[1].buf, inbuf, msg[1].len);

		break;
	case 1:
		if ((msg[0].flags & I2C_M_RD) ||
		    msg[0].len + 2 > sizeof(buf6)) {
			ret = -EINVAL;
			break;
		}
		buf6[0] = msg[0].len+1;//lenth
		buf6[1] = msg[0].addr<<1;//addr
		for(i=0;i<msg[0].len;i++) {
			buf6[2+i] = msg[0].buf[i];//register
		}
		if (tbs5530_op_rw(d->udev, 0x80, 0, 0,
			buf6, msg[0].len+2, tbs5530_WRITE_MSG) !=
			msg[0].len + 2)
			ret = -EREMOTEIO;
		break;
	default:
		ret = -EOPNOTSUPP;
		break;
	}

	mutex_unlock(&d->i2c_mutex);
	return ret;
}

static u32 tbs5530_i2c_func(struct i2c_adapter *adapter)
{
	return I2C_FUNC_I2C;
}

static struct i2c_algorithm tbs5530_i2c_algo = {
	.master_xfer = tbs5530_i2c_transfer,
	.functionality = tbs5530_i2c_func,
};



static int tbs5530_read_mac_address(struct dvb_usb_device *d, u8 mac[6])
{
	int i;
	u8 ibuf[3];

	/* the MAC lives at EEPROM offset 16..21: no need to dump all 256 bytes */
	for (i = 0; i < 6; i++) {
		ibuf[0] = 1;	/* length */
		ibuf[1] = 0xa0;	/* eeprom addr */
		ibuf[2] = 16 + i;	/* register */
		if (tbs5530_op_rw(d->udev, 0x90, 0, 0, ibuf, 3,
				  tbs5530_WRITE_MSG) != 3 ||
		    tbs5530_op_rw(d->udev, 0x91, 0, 0, ibuf, 1,
				  tbs5530_READ_MSG) != 1) {
			err("read eeprom failed.");
			return -EIO;
		}
		mac[i] = ibuf[0];
	}
	return 0;
}

static struct dvb_usb_device_properties tbs5530_properties;
static struct cxd2878_config tbs5530_cfg = {

		.addr_slvt = 0x64,
		.xtal      = SONY_DEMOD_XTAL_24000KHz,
		.tuner_addr = 0x60,
		.tuner_xtal = SONY_ASCOT3_XTAL_24000KHz,
		.ts_mode	= 1,
		.ts_ser_data = 0,
		.ts_clk = 1,
		.ts_clk_mask= 1,
		.ts_valid = 0,
		.atscCoreDisable = 0,
		.lock_flag = 1,
		.write_properties = NULL,
		.read_properties = NULL,
	};



static int tbs5530_sat_streaming_ctrl(struct dvb_usb_adapter*adap,int onoff) //for open dvbs ts switch
{
	struct dvb_usb_device *d = adap->dev;
	u8 buf[20];
	buf[0] = 10;
	buf[1] = 1;
	tbs5530_op_rw(d->udev, 0x8a, 0, 0,
			buf, 2, tbs5530_WRITE_MSG);

	return 0;
}
static int tbs5530_ter_cable_streaming_ctrl(struct dvb_usb_adapter*adap,int onoff)//for open dvbt/c ts
{
	struct dvb_usb_device *d = adap->dev;
	u8 buf[20];
	buf[0] = 10;
	buf[1] = 0;
	tbs5530_op_rw(d->udev, 0x8a, 0, 0,
			buf, 2, tbs5530_WRITE_MSG);

	return 0;
}
static int tbs5530_frontend_cxd2878_attach(struct dvb_usb_adapter *adap)
{
	struct dvb_usb_device *d = adap->dev;

	/* attach frontend */
	adap->fe_adap[0].fe = dvb_attach(cxd2878_attach, &tbs5530_cfg, &d->i2c_adap);

	if (adap->fe_adap[0].fe != NULL) {
		char *name = adap->fe_adap[0].fe->ops.info.name;

		scnprintf(name, sizeof(adap->fe_adap[0].fe->ops.info.name),
			  "%.59s DVB-T/T2/C/C2,ISDB-T/C,ATSC1.0",
			  d->props.devices[0].name);
		return 0;
	}

	return -EIO;
}
static int tbs5530_frontend_m88rs6060_attach(struct dvb_usb_adapter *adap)
{
	struct dvb_usb_device *d = adap->dev;
	struct tbs5530_state *st = d->priv;
	struct i2c_client *client;
	struct i2c_board_info info;
	struct m88rs6060_cfg m88rs6060_config;
	u8 buf[20];
	/* attach frontend */
	memset(&m88rs6060_config,0,sizeof(m88rs6060_config));
	m88rs6060_config.fe = &adap->fe_adap[1].fe;
	m88rs6060_config.clk = 27000000;
	m88rs6060_config.i2c_wr_max = 33;
	m88rs6060_config.ts_mode = MtFeTsOutMode_Common;
	m88rs6060_config.ts_pinswitch = 0;
	m88rs6060_config.envelope_mode = 0;
	m88rs6060_config.demod_adr = 0x69;
	m88rs6060_config.tuner_adr = 0x2c;
	m88rs6060_config.repeater_value = 0x11;

	memset(&info, 0, sizeof(struct i2c_board_info));
	strscpy(info.type, "m88rs6060", I2C_NAME_SIZE);
	info.addr = 0x69;
	info.platform_data = &m88rs6060_config;
	request_module(info.type);
	client = i2c_new_client_device(&d->i2c_adap,&info);
	if (!i2c_client_has_driver(client)) {
		i2c_unregister_device(client);	/* no-op for an ERR_PTR */
		return -ENODEV;
	}
	if (!try_module_get(client->dev.driver->owner)) {
		i2c_unregister_device(client);
		return -ENODEV;
	}
	st->i2c_client_demod = client;

	buf[0] = 0;
	buf[1] = 0;
	if (tbs5530_op_rw(d->udev, 0xb7, 0, 0,
			buf, 2, tbs5530_WRITE_MSG) != 2)
		goto err_bridge;
	buf[0] = 8;
	buf[1] = 1;
	if (tbs5530_op_rw(d->udev, 0x8a, 0, 0,
			buf, 2, tbs5530_WRITE_MSG) != 2)
		goto err_bridge;
	msleep(10);

	scnprintf(adap->fe_adap[1].fe->ops.info.name,
		  sizeof(adap->fe_adap[1].fe->ops.info.name),
		  "%.51s DVB-S/S2/S2X", d->props.devices[0].name);
	return 0;

err_bridge:
	err("bridge power-up failed");
	module_put(client->dev.driver->owner);
	i2c_unregister_device(client);
	st->i2c_client_demod = NULL;
	adap->fe_adap[1].fe = NULL;
	return -EIO;
}
static struct usb_device_id tbs5530_table[] = {
	{USB_DEVICE(0x734c, 0x5530)},
	{ }
};

MODULE_DEVICE_TABLE(usb, tbs5530_table);

static int tbs5530_load_firmware(struct usb_device *dev,
			const struct firmware *frmwr)
{
	u8 *b, *p;
	int ret = 0, i;
	u8 reset;
	const struct firmware *fw;
	switch (dev->descriptor.idProduct) {
	case 0x5530:
		ret = request_firmware(&fw, tbs5530_properties.firmware, &dev->dev);
		if (ret != 0) {
			err("did not find the firmware file. (%s) "
			"Please see linux/Documentation/dvb/ for more details "
			"on firmware-problems.", tbs5530_properties.firmware);
			return ret;
		}
		break;
	default:
		fw = frmwr;
		break;
	}
	info("start downloading tbs5530 firmware");
	p = kmalloc(fw->size, GFP_KERNEL);
	reset = 1;
	/*stop the CPU*/
	tbs5530_op_rw(dev, 0xa0, 0x7f92, 0, &reset, 1, tbs5530_WRITE_MSG);
	tbs5530_op_rw(dev, 0xa0, 0xe600, 0, &reset, 1, tbs5530_WRITE_MSG);

	if (p != NULL) {
		memcpy(p, fw->data, fw->size);
		for (i = 0; i < fw->size; i += 0x40) {
			b = (u8 *) p + i;
			if (tbs5530_op_rw(dev, 0xa0, i, 0, b , 0x40,
					tbs5530_WRITE_MSG) != 0x40) {
				err("error while transferring firmware");
				ret = -EINVAL;
				break;
			}
		}
		/* restart the CPU */
		reset = 0;
		if (ret || tbs5530_op_rw(dev, 0xa0, 0x7f92, 0, &reset, 1,
					tbs5530_WRITE_MSG) != 1) {
			err("could not restart the USB controller CPU.");
			ret = -EINVAL;
		}
		if (ret || tbs5530_op_rw(dev, 0xa0, 0xe600, 0, &reset, 1,
					tbs5530_WRITE_MSG) != 1) {
			err("could not restart the USB controller CPU.");
			ret = -EINVAL;
		}

		msleep(100);
		kfree(p);
	}
	return ret;
}

static struct dvb_usb_device_properties tbs5530_properties = {
	.caps = DVB_USB_IS_AN_I2C_ADAPTER,
	.usb_ctrl = DEVICE_SPECIFIC,
	.firmware = "dvb-usb-id5530.fw",
	.size_of_priv = sizeof(struct tbs5530_state),
	.no_reconnect = 1,

	.i2c_algo = &tbs5530_i2c_algo,

	.generic_bulk_ctrl_endpoint = 0x81,
	/* parameter for the MPEG2-data transfer */
	.num_adapters = 1,
	.download_firmware = tbs5530_load_firmware,
	.read_mac_address = tbs5530_read_mac_address,
	.adapter = {{
		.num_frontends = 2,
		.fe = {{
			.frontend_attach = tbs5530_frontend_cxd2878_attach,
			.streaming_ctrl = tbs5530_ter_cable_streaming_ctrl,
			.tuner_attach = NULL,
			.stream = {
				.type = USB_BULK,
				.count = 8,
				.endpoint = 0x82,
				.u = {
					.bulk = {
						.buffersize = 4096,
					}
				}
			},
		},{
			.frontend_attach = tbs5530_frontend_m88rs6060_attach,
			.streaming_ctrl = tbs5530_sat_streaming_ctrl,
			.tuner_attach = NULL,
			.stream = {
				.type = USB_BULK,
				.count = 8,
				.endpoint = 0x82,
				.u = {
					.bulk = {
						.buffersize = 4096,
					}
				}
			},

		}

		},

	}},

	.num_device_descs = 1,
	.devices = {
		{"TurboSight TBS 5530 DVB-T2/T/C/S/S2/S2x,ISDB-T,ATSC1.0",
			{&tbs5530_table[0], NULL},
			{NULL},
		}
	}
};

static int tbs5530_probe(struct usb_interface *intf,
		const struct usb_device_id *id)
{
	if (0 == dvb_usb_device_init(intf, &tbs5530_properties,
			THIS_MODULE, NULL, adapter_nr)) {
		return 0;
	}
	return -ENODEV;
}

static void tbs5530_disconnect(struct usb_interface *intf)
{
	struct dvb_usb_device *d = usb_get_intfdata(intf);
	struct module *demod_owner = NULL;

	/*
	 * frontend_attach() pinned the demod module. The i2c client itself is
	 * removed by the i2c core when dvb_usb_device_exit() deletes the
	 * adapter, so the reference may only be dropped after that.
	 */
	if (d && d->priv) {
		struct tbs5530_state *st = d->priv;

		if (st->i2c_client_demod && st->i2c_client_demod->dev.driver)
			demod_owner = st->i2c_client_demod->dev.driver->owner;
	}

	dvb_usb_device_exit(intf);

	module_put(demod_owner);
}

static struct usb_driver tbs5530_driver = {
	.name = "tbs5530",
	.probe = tbs5530_probe,
	.disconnect = tbs5530_disconnect,
	.id_table = tbs5530_table,
};

static int __init tbs5530_module_init(void)
{
	int ret =  usb_register(&tbs5530_driver);
	if (ret)
		err("usb_register failed. Error number %d", ret);

	return ret;
}

static void __exit tbs5530_module_exit(void)
{
	usb_deregister(&tbs5530_driver);
}

module_init(tbs5530_module_init);
module_exit(tbs5530_module_exit);

MODULE_AUTHOR("Davin  <Davin@tbsdtv.com>");
MODULE_DESCRIPTION("TurboSight TBS 5530 driver");
MODULE_VERSION("1.0");
MODULE_LICENSE("GPL");
