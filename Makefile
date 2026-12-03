CC ?= gcc
CFLAGS ?= -Wall -Wextra -O2

ifeq ($(OS),Windows_NT)
  TARGET = server.exe
  LDLIBS = -lws2_32
  RM = del /Q
else
  TARGET = server
  LDLIBS =
  RM = rm -f
endif

.PHONY: all clean run

all: $(TARGET)

$(TARGET): server.c
	$(CC) $(CFLAGS) -o $(TARGET) server.c $(LDLIBS)

run: $(TARGET)
	./$(TARGET) 8080 .

clean:
	$(RM) $(TARGET)
