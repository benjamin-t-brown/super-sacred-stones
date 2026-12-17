cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(fe8_vita_probe LANGUAGES C ASM)
include("${VITASDK}/share/vita.cmake" REQUIRED)

# Distinct Title ID for the standalone aliasing probe (not the game bubble).
set(VITA_APP_NAME "FE8 Vita Alias Probe")
set(VITA_TITLEID  "FE8SPRB01")
set(VITA_VERSION  "01.00")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -Wall -Wextra -O2 -fno-lto")

add_executable(fe8_vita_probe
  src/main.c
  src/pointer_init.c
  src/regions.S
)

target_link_libraries(fe8_vita_probe
  SceDisplay_stub
  SceCtrl_stub
  SceIofilemgr_stub
  SceLibKernel_stub
)

# Keep the symbolic aliases and emit a standalone SELF + VPK.
vita_create_self(fe8_vita_probe.self fe8_vita_probe
  UNSAFE
)
vita_create_vpk(fe8_vita_probe.vpk ${VITA_TITLEID} fe8_vita_probe.self
  VERSION ${VITA_VERSION}
  NAME "${VITA_APP_NAME}"
)
