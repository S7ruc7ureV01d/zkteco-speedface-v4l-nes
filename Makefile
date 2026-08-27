# InfoNES for the ZKTeco SpeedFace V4L
#
# Builds a static musl binary, same approach as fbDOOM in the sibling
# project - the device's 4.9.37 kernel refuses to exec anything built
# with a modern glibc cross-toolchain ("FATAL: kernel too old"), so
# this links against musl statically instead of the device's own
# glibc 2.24.

CROSS_COMPILE ?=
CXX = $(CROSS_COMPILE)g++
LDFLAGS ?= -static -Wl,-s,--gc-sections

CXXFLAGS = -O2 -fno-exceptions -fno-rtti -Wall -Isrc -Isrc/zkt

SRC = src/K6502.cpp \
      src/InfoNES.cpp \
      src/InfoNES_Mapper.cpp \
      src/InfoNES_pAPU.cpp \
      src/zkt/InfoNES_System_ZKT.cpp

OBJ = $(SRC:.cpp=.o)

all: infones

infones: $(OBJ)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(OBJ) -lm

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f $(OBJ) infones

.PHONY: all clean
