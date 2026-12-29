CC = cl65
TARGET = atari
CFLAGS = -t $(TARGET) -O
OUT = marchewka.xex

all: $(OUT)

$(OUT): marchewka.c
	$(CC) $(CFLAGS) -o $(OUT) marchewka.c

clean:
	rm -f $(OUT) marchewka.o
