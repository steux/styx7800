# Styx7800 build. Needs cc7800 and dasm in the PATH, and the cc7800 headers.
CC7800 ?= cc7800
CC7800_HEADERS ?= $(HOME)/cc7800/headers
PYTHON ?= python3

all: styx.a78

styx.a78: src/styx.c src/styx_gfx.c src/styx_tables.c
	cd src && $(CC7800) -v -I$(CC7800_HEADERS) styx.c -o ../styx.a78

# Regenerates the ROM graphics and window tables (optional argument: PICTURE=image.png)
gfx:
	$(PYTHON) tools/gen_gfx.py $(PICTURE) > src/styx_gfx.c

# Runs the simulator: 60 frames, then a screenshot in /tmp
sim: styx.a78
	$(PYTHON) tools/sim7800.py styx.a78 /tmp/styx "60:s" 1,2,3

.PHONY: all gfx sim
