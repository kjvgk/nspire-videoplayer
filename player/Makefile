GCC = nspire-gcc
LD = nspire-ld
GENZEHN = genzehn

GCCFLAGS = -Wall -marm -O3 -Wno-unused-function -Wno-unused-parameter -Wno-sign-compare -Wno-format-truncation -Isrc
LDFLAGS = -lm
ZEHNFLAGS = --name "VidPlayer" --author "TI-Video" --notice "MPEG-1 Video Player" --uses-lcd-blit true

EXE = vidplayer
OBJS = src/main.o

all: $(EXE).tns

src/pl_mpeg.h:
	curl -fsSL https://raw.githubusercontent.com/phoboslab/pl_mpeg/master/pl_mpeg.h -o src/pl_mpeg.h

src/main.o: src/main.c src/font.h src/pl_mpeg.h
	$(GCC) $(GCCFLAGS) -c $< -o $@

$(EXE).elf: $(OBJS)
	$(LD) $^ -o $@ $(LDFLAGS)

$(EXE).tns: $(EXE).elf
	$(GENZEHN) --input $^ --output $@.zehn $(ZEHNFLAGS)
	make-prg $@.zehn $@
	rm -f $@.zehn

clean:
	rm -f src/*.o $(EXE).elf $(EXE).tns $(EXE).tns.zehn
