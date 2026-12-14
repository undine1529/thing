# Starter pspdev Makefile. Needs the pspdev toolchain (psp-g++) and SDL3 built for PSP.
# TODO: add the TH14 runtime sources (the th11_* / GraphicsDevice / Application / AnmRenderer files) to RUNTIME_OBJS
# and its include path to INCDIR.
TARGET = TH14
RUNTIME_OBJS =
OBJS = main.o Host.o Renderer.o $(RUNTIME_OBJS)

INCDIR =
CFLAGS = -O2 -G0 -Wall
CXXFLAGS = $(CFLAGS) -std=gnu++17
ASFLAGS = $(CFLAGS)
LIBDIR =
LIBS = -lSDL3 -lpspgum -lpspgu -lpspdisplay -lpspctrl -lpsppower -lpsprtc -lpspaudio -lm -lstdc++

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = Touhou 14 (PSP)
# PSP_EBOOT_ICON = ICON0.PNG

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
