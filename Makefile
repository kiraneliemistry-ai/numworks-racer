# Apex racer. `make` builds the simulator app; `make test` runs the autopilot self-test with screenshots.
EPSILON ?= ../numworks-epsilon/epsilon
SIM ?= $(EPSILON)/output/release/macos/epsilon.app/Contents/MacOS/Epsilon
CFLAGS = -I$(EPSILON)/eadk/include/eadk -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter

output/apex.nwb: src/main.c
	@mkdir -p output
	clang $(CFLAGS) -shared -undefined dynamic_lookup $< -o $@

run: output/apex.nwb
	$(SIM) --nwb $<

test: output/apex.nwb
	@rm -rf output/test && mkdir -p output/test
	RACER_TEST=$(CURDIR)/output/test $(SIM) --headless --nwb $<
	@for f in output/test/*.ppm; do magick $$f $${f%.ppm}.png && rm $$f; done
	@magick montage output/test/render*.png -tile 3x -geometry +2+2 output/test/sheet.png

.PHONY: run test

# Calculator build (.nwa), the same flags as NumWorks' external_app.mak. `make install` needs the calculator
# plugged in on its "calculator is connected" screen; it replaces the apps currently installed.
NWLINK = npx --yes -- nwlink@1.0.0
DEV_OPT ?= -O2 -fno-math-errno  # speed over size (+3 KB); math-errno off: a square root is one instruction, not a call
DEV_CFLAGS = $(shell $(NWLINK) eadk-cflags-device) -std=c11 $(DEV_OPT) -Wall -fdata-sections -ffunction-sections -flto -fno-fat-lto-objects -fwhole-program -fvisibility=internal
DEV_LDFLAGS = $(shell $(NWLINK) eadk-ldflags-device) --specs=nano.specs -Wl,-e,main -Wl,-u,eadk_app_name -Wl,-u,eadk_app_icon -Wl,-u,eadk_api_level -Wl,--gc-sections -flinker-output=nolto-rel

output/device/icon.o: src/icon.png
	@mkdir -p output/device
	$(NWLINK) png-icon-o $< $@

output/device/apex.nwa: src/main.c output/device/icon.o
	arm-none-eabi-gcc $(DEV_CFLAGS) $(DEV_LDFLAGS) src/main.c output/device/icon.o -lm -o $@

device: output/device/apex.nwa

# The same with a time breakdown in the HUD (tenths of a ms a frame: Physics Scene sOrt Fill Display-push Hud)
output/device/apex_prof.nwa: src/main.c output/device/icon.o
	arm-none-eabi-gcc $(DEV_CFLAGS) -DPROFILE $(DEV_LDFLAGS) src/main.c output/device/icon.o -lm -o $@
device-profile: output/device/apex_prof.nwa
install-profile: output/device/apex_prof.nwa
	$(NWLINK) install-nwa $<

install: output/device/apex.nwa
	$(NWLINK) install-nwa $<

.PHONY: device install device-profile install-profile

# Mac version with the live tuning panel: `make mac` builds output/mac/Apex.app, `make mac-run` opens it.
MAC_APP = output/mac/Apex.app
$(MAC_APP)/Contents/MacOS/Apex: src/main.c mac/apex_mac.m
	@mkdir -p $(dir $@)
	@printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict><key>CFBundleExecutable</key><string>Apex</string><key>CFBundleIdentifier</key><string>local.apex.racer</string><key>CFBundleName</key><string>Apex</string><key>CFBundlePackageType</key><string>APPL</string><key>NSHighResolutionCapable</key><true/></dict></plist>\n' > $(MAC_APP)/Contents/Info.plist
	clang -O2 -fobjc-arc -I$(EPSILON)/eadk/include/eadk -Wall -Wno-unused-parameter -Dmain=apex_main -DVIEW_SCALE=apex_scale -DW=apex_w -DH=apex_h -DW_MAX=8192 -DH_MAX=4096 -DMAX_POLYS=6000 -DCORNER_INT=int32_t -DGHOST_FILE='"$(CURDIR)/ghost.bin"' -c src/main.c -o output/mac/game.o
	clang -O2 -fobjc-arc -I$(EPSILON)/eadk/include/eadk -Wall -DTUNING_FILE='"$(CURDIR)/tuning.txt"' mac/apex_mac.m output/mac/game.o -framework Cocoa -o $@

mac: $(MAC_APP)/Contents/MacOS/Apex
mac-run: mac
	open $(MAC_APP)

.PHONY: mac mac-run

# Fit the grip-driving sliders to the realistic reference car (tools/fit/fit.c)
output/fit: tools/fit/fit.c src/main.c
	@mkdir -p output
	clang -O2 -I$(EPSILON)/eadk/include/eadk -Wno-unused-parameter -Wno-unused-function -w tools/fit/fit.c -o $@ -lm
fit: output/fit
	./output/fit
.PHONY: fit
