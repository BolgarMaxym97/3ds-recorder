# Host build of prep/ + its test driver: make -C tests/prep  ->  build/host_prep
ROOT := ../..
AAC  := $(ROOT)/third_party/vo-aacenc
SRC  := host_prep.c $(ROOT)/prep/source/prep.c $(ROOT)/prep/source/clip.c $(wildcard $(ROOT)/codec/source/*.c) \
        $(wildcard $(AAC)/aacenc/src/*.c) $(wildcard $(AAC)/aacenc/basic_op/*.c) $(AAC)/common/cmnMemory.c
INC  := -I$(ROOT)/prep/include -I$(ROOT)/codec/include -I$(ROOT)/tools/r3dconv -I$(ROOT)/third_party/minih264 \
        -I$(AAC)/aacenc/inc -I$(AAC)/aacenc/basic_op -I$(AAC)/common/include

$(ROOT)/build/host_prep: $(SRC) $(wildcard $(ROOT)/prep/source/parts/*.c) $(ROOT)/prep/include/prep.h $(ROOT)/prep/include/clip.h
	$(CC) -O2 -DPREP_PLAIN_C -w $(INC) $(SRC) -lm -lpthread -o $@

# r3d_unwrap alone (run.sh: a replay clip's MP4 against its recording's)
$(ROOT)/build/host_unwrap: host_unwrap.c $(ROOT)/prep/source/unwrap.c $(ROOT)/prep/source/clip.c
	$(CC) -O2 $(INC) $^ -o $@
