# MinGW (Windows). SDL2 for MinGW: put the headers in ./include/SDL2 and the
# libraries (libSDL2.a / libSDL2main.a or the .dll.a import libs) in ./lib
INCLUDES= -I ./include
FLAGS = -O3 -std=c++11
LIBS = -L ./lib -lmingw32 -lSDL2main -lSDL2 -lws2_32 -lstdc++ -lm

OBJECTS=./build/6502.o ./build/z80.o ./build/esp_modem.o

HEADERS=./include/card_saturn_mem.h ./include/card_videx.h ./include/card_prodos.h ./include/card_diskii.h \
	./include/card_ssc.h ./include/card_mockingboard.h ./include/card_z80softcard.h ./include/apple_audio.h \
	./include/config.h ./include/6502.h ./include/z80.h \
	./include/esp_modem.h ./include/serial.h ./include/net.h

all: ${OBJECTS} ./src/main.cpp ${HEADERS}
	g++ ${FLAGS} ${INCLUDES} ./src/main.cpp ${OBJECTS} ${LIBS} -o ./bin/main.exe

./build/6502.o:src/6502.cpp include/6502.h
	g++ ${FLAGS} ${INCLUDES} ./src/6502.cpp -c -o ./build/6502.o

./build/z80.o:src/z80.cpp include/z80.h
	g++ ${FLAGS} ${INCLUDES} ./src/z80.cpp -c -o ./build/z80.o

./build/esp_modem.o:src/esp_modem.cpp include/esp_modem.h include/serial.h include/net.h
	g++ ${FLAGS} ${INCLUDES} ./src/esp_modem.cpp -c -o ./build/esp_modem.o

clean:
	del build\* /q
	del bin\main.exe /q
