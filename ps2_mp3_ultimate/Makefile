EE_CFLAGS += -Os -ffunction-sections -fdata-sections
EE_BIN = ps2_mp3_ultimate.elf
EE_OBJS = main.o iomanX_irx.o fileXio_irx.o bdm_irx.o bdmfs_fatfs_irx.o usbd_irx.o usbmass_bd_irx.o audsrv_irx.o cdfs_irx.o

EE_INCS += -I$(PS2SDK)/ports/include -I$(GSKIT)/include
EE_LDFLAGS += -Wl,--gc-sections  -L$(PS2SDK)/ports/lib -L$(GSKIT)/lib
EE_LIBS += -lgskit -ldmakit -lpad -laudsrv -lpatches -lcdvd -lm

all: $(EE_BIN)

iomanX_irx.c:
	$(PS2SDK)/bin/bin2c $(PS2SDK)/iop/irx/iomanX.irx iomanX_irx.c iomanX_irx

fileXio_irx.c:
	$(PS2SDK)/bin/bin2c $(PS2SDK)/iop/irx/fileXio.irx fileXio_irx.c fileXio_irx

bdm_irx.c:
	$(PS2SDK)/bin/bin2c $(PS2SDK)/iop/irx/bdm.irx bdm_irx.c bdm_irx

bdmfs_fatfs_irx.c:
	$(PS2SDK)/bin/bin2c $(PS2SDK)/iop/irx/bdmfs_fatfs.irx bdmfs_fatfs_irx.c bdmfs_fatfs_irx

usbd_irx.c:
	$(PS2SDK)/bin/bin2c $(PS2SDK)/iop/irx/usbd.irx usbd_irx.c usbd_irx

usbmass_bd_irx.c:
	$(PS2SDK)/bin/bin2c $(PS2SDK)/iop/irx/usbmass_bd.irx usbmass_bd_irx.c usbmass_bd_irx

audsrv_irx.c:
	$(PS2SDK)/bin/bin2c $(PS2SDK)/iop/irx/audsrv.irx audsrv_irx.c audsrv_irx

cdfs_irx.c:
	$(PS2SDK)/bin/bin2c $(PS2SDK)/iop/irx/cdfs.irx cdfs_irx.c cdfs_irx

clean:
	rm -f $(EE_BIN) $(EE_OBJS) *_irx.c

include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal

strip:
	mips64r5900el-ps2-elf-strip -s $(EE_BIN)
