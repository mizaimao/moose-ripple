# Built on the Linux host. Link these objects ahead of llvm-mingw's static libraries.
SHIM := $(dir $(lastword $(MAKEFILE_LIST)))../compat/k32shim.c
CRT_OBJECTS := $(addsuffix .o,$(CRT_ROUTINES))
# Routines whose file name the stdio folder also has: taken from gdtoa by name (gd-NAME.o).
GD_OBJECTS := $(addprefix gd-,$(addsuffix .o,$(GD_ROUTINES)))
OBJECTS := k32shim.o $(CRT_OBJECTS) $(GD_OBJECTS)
CPU_FLAGS := -O2 -march=pentium2 -femulated-tls
# Match the 32-bit MSVCRT configuration and its printf ABI.
CRT_FLAGS := -mno-sse -mno-sse2 -std=gnu99 -fno-builtin -D_CRTBLD -I$(CRT)/math \
                -D_WIN32_WINNT=0x0f00 -D__MSVCRT_VERSION__=0x600 -D__USE_MINGW_ANSI_STDIO=0

.DELETE_ON_ERROR:
runtime.stamp: $(OBJECTS)
	touch $@

$(OBJECTS): $(lastword $(MAKEFILE_LIST)) $(CC)
k32shim.o: $(SHIM)
	$(CC) $(CPU_FLAGS) -Wall -Werror -c $(SHIM) -o $@

vpath %.c $(CRT)/stdio:$(CRT)/gdtoa:$(CRT)/math:$(CRT)/math/x86:$(CRT)/misc
$(CRT_OBJECTS): %.o: %.c
	$(CC) $(CPU_FLAGS) $(CRT_FLAGS) -MMD -MP -c $< -o $@

$(GD_OBJECTS): gd-%.o: $(CRT)/gdtoa/%.c
	$(CC) $(CPU_FLAGS) $(CRT_FLAGS) -MMD -MP -c $< -o $@

-include $(CRT_OBJECTS:.o=.d) $(GD_OBJECTS:.o=.d)
