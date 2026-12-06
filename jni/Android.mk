LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)
LOCAL_MODULE           := FreeaimlikeVCNE
LOCAL_MODULE_FILENAME  := libFreeaimlikeVCNE
LOCAL_SRC_FILES        := main.cpp
MOD_SRC := $(wildcard $(LOCAL_PATH)/mod/*.cpp)
LOCAL_SRC_FILES        += $(MOD_SRC:$(LOCAL_PATH)/%=%)
LOCAL_C_INCLUDES       += $(LOCAL_PATH)
LOCAL_CFLAGS           += -O2 -mfloat-abi=softfp -mfpu=vfpv3-d16 -DNDEBUG -DAML32
LOCAL_CPPFLAGS         += -std=c++17 -fexceptions -fno-rtti
LOCAL_LDLIBS           += -llog -ldl
include $(BUILD_SHARED_LIBRARY)
