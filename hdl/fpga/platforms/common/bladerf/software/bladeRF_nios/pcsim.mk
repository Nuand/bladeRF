#------------------------------------------------------------------------------
#              VARIABLES TO BE DEFINED BY PLATFORM MAKEFILE
#------------------------------------------------------------------------------

#  - FPGA_COMMON_DIR    : Path to fpga_common
#  - BLADERF_COMMON_DIR : Path to common bladeRF_nios dir
#  - NIOS_BUILD_OUTDIR  : Path to place the Nios build products

#------------------------------------------------------------------------------
#              MAKEFILE TARGETS
#------------------------------------------------------------------------------

INCLUDES := -I $(FPGA_COMMON_DIR)/include \
            -I $(BLADERF_COMMON_DIR)/src \
            -I src \
            -I ../../../../../../host/libraries/libbladeRF/include

CFLAGS := -Wall -Wextra -Wno-unused-parameter \
          -O0 -ggdb3 -DBLADERF_NIOS_PC_SIMULATION \
          $(INCLUDES)

SRC := $(wildcard $(BLADERF_COMMON_DIR)/src/*.c) \
       $(wildcard src/*.c) \
       $(FPGA_COMMON_DIR)/src/band_select.c

all bladeRF_nios.sim: $(NIOS_BUILD_OUTDIR)/bladeRF_nios.sim

check: all
	$(NIOS_BUILD_OUTDIR)/bladeRF_nios.sim

$(NIOS_BUILD_OUTDIR)/bladeRF_nios.sim: $(SRC)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) $^ -o $@

clean:
	rm -f $(NIOS_BUILD_OUTDIR)/bladeRF_nios.sim

.PHONY: all bladeRF_nios.sim check clean
