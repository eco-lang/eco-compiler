# Builds each Elm program as a shared library and links its C++ host against it.
#
#     make
#     ./upcase < Makefile
#     ./orders
#     echo hello > notes.txt && ./vault
#
# The embedding headers are found next to the `eco` on the PATH, in <prefix>/include (override with
# ECO_INCLUDE=...).

ECO ?= eco
CXX ?= c++
ECO_INCLUDE ?= $(dir $(realpath $(shell command -v $(ECO))))../include

all: upcase orders vault

upcase: host.cpp build/libupcase.so
	$(CXX) -std=c++20 -O2 -Wall -Wextra -I$(ECO_INCLUDE) host.cpp \
		-Lbuild -l:libupcase.so -lm -Wl,-rpath,'$$ORIGIN/build' -o $@

build/libupcase.so: src/Upcase.elm elm.json
	$(ECO) make src/Upcase.elm --output=$@

orders: orders.cpp build/liborders.so
	$(CXX) -std=c++20 -O2 -Wall -Wextra -I$(ECO_INCLUDE) orders.cpp \
		-Lbuild -l:liborders.so -lm -Wl,-rpath,'$$ORIGIN/build' -o $@

build/liborders.so: src/Orders.elm elm.json
	$(ECO) make src/Orders.elm --output=$@

vault: vault.cpp build/libvault.so
	$(CXX) -std=c++20 -O2 -Wall -Wextra -I$(ECO_INCLUDE) vault.cpp \
		-Lbuild -l:libvault.so -lm -Wl,-rpath,'$$ORIGIN/build' -o $@

build/libvault.so: src/Vault.elm elm.json
	$(ECO) make src/Vault.elm --output=$@

clean:
	rm -rf build upcase orders vault

.PHONY: all clean
