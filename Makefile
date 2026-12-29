# make: build/One31.app. Needs the Xcode command line tools (clang, python3). Nothing of Microsoft's is needed to build.
CXX = clang++ -std=c++20 -O2 -g -fobjc-arc -arch arm64 -mmacosx-version-min=14.0
LIBS = -framework AudioToolbox -framework Cocoa -framework CoreAudio -framework CoreText -framework ImageIO -framework IOSurface -framework Metal -framework QuartzCore
BOTH = cpu.cpp jit.cpp audio.mm setup.cpp shell.mm
ONE = $(patsubst %,build/o/%.o,$(BOTH) host.cpp app.mm scale.mm)
TWO = $(patsubst %,build/o/%.o,$(BOTH) $(addprefix core/,kernel.cpp gdi.cpp user.cpp menu.cpp controls.cpp misc.cpp text.mm mac.mm))
D = build/drivers
DRV = $(addprefix $(D)/,W31MOUSE.DRV W31DISP.DRV W31DISP.CPL W31SND.DRV W31MAP.DRV W31CTL.EXE)
APP = build/One31.app
all: $(APP)/Contents/MacOS/One31
build/o/%.o: src/% $(wildcard src/*.h src/core/*.h)
	@mkdir -p $(dir $@)
	$(CXX) -c -o $@ $<
build/one31: $(ONE)
	$(CXX) -o $@ $(ONE) $(LIBS)
build/one31core: $(TWO)
	$(CXX) -o $@ $(TWO) $(LIBS)
build/One31.icns: tools/icon.mm
	@mkdir -p build/One31.iconset
	$(CXX) -o build/icon $< -framework Cocoa && build/icon build/icon.png
	for s in 16 32 128 256 512; do sips -z $$s $$s build/icon.png --out build/One31.iconset/icon_$${s}x$$s.png; sips -z $$((s*2)) $$((s*2)) build/icon.png --out build/One31.iconset/icon_$${s}x$$s@2x.png; done > /dev/null
	iconutil -c icns -o $@ build/One31.iconset
$(APP)/Contents/MacOS/One31: build/one31 build/one31core $(DRV) src/Info.plist build/One31.icns
	rm -rf $(APP) && mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources/drivers
	cp src/Info.plist $(APP)/Contents/ && cp build/One31.icns $(APP)/Contents/Resources/ && cp $(DRV) $(APP)/Contents/Resources/drivers/
	cp build/one31 $@ && cp build/one31core $(APP)/Contents/MacOS/One31Core
	strip -S $@ $(APP)/Contents/MacOS/One31Core # without the paths of the folder it was built in
	codesign -s - -f $(APP)/Contents/MacOS/One31Core && codesign -s - -f $(APP)
drivers: $(DRV)
MK = @mkdir -p $(D) && python3 tools/mkdrv.py
# the same code twice: MMSYSTEM does not take one procedure both as MIDI device and as MIDI Mapper
$(D)/W31MAP.DRV: src/drv/sound.s tools/mkdrv.py
	$(MK) $< $@ W31MAP "midimapper:One31 MIDI Mapper" WEP=1 DRIVERPROC=2 WODMESSAGE=3 MODMESSAGE=4
$(D)/W31SND.DRV: src/drv/sound.s tools/mkdrv.py
	$(MK) $< $@ W31SND "wave,midi:One31 sound" WEP=1 DRIVERPROC=2 WODMESSAGE=3 MODMESSAGE=4
$(D)/W31DISP.CPL: src/drv/display.cpl.s tools/cplres.py tools/mkdrv.py
	$(MK) $< $@ W31CPL "One31 display settings" CPLAPPLET=1 DLGPROC=2 ASKPROC=3 WEP=4 OWN:tools/cplres.py
# without cursors, icons and button pictures: src/setup.cpp adds those of the user's own V7VGA.DRV
$(D)/W31DISP.DRV: tools/gendisp.py tools/mkdrv.py
	@mkdir -p build && python3 tools/gendisp.py > build/display.s
	$(MK) build/display.s $@ DISPLAY "DISPLAY : 100, 96, 96 : One31 256 colors" $$(python3 tools/gendisp.py names)
$(D)/W31MOUSE.DRV: src/drv/mouse.s tools/mkdrv.py
	$(MK) $< $@ MOUSE "One31 absolute mouse" INQUIRE=1 ENABLE=2 DISABLE=3 WEP=8
$(D)/W31CTL.EXE: src/drv/control.s tools/probe/mkexe.py
	@mkdir -p $(D) && python3 tools/probe/mkexe.py $< $@ W31CTL "One31 helper"
clean:
	rm -rf build/o build/drivers build/one31 build/one31core $(APP)
.PHONY: all drivers clean
