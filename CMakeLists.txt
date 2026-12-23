cmake_minimum_required(VERSION 3.10)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Variabile VITASDK non definita!")
  endif()
endif()

project(FNFVita C CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "Friday Night Funkin'")
set(VITA_TITLEID  "FNFV00001")
set(VITA_VERSION  "01.10")

set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -O3 -fno-pic -fno-pie -ffunction-sections -fdata-sections")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++17 -Wall -O3 -fno-rtti -fno-pic -fno-pie -ffunction-sections -fdata-sections")
# Spostato .init_array a 0x81400000 per evitare sovrapposizione con .ARM.extab/.ARM.exidx
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--gc-sections -Wl,-z,max-page-size=0x1000 -Wl,--section-start=.init_array=0x81400000")

add_executable(${PROJECT_NAME}
  src/main.cpp
  src/ModManager.cpp
  src/ModOptimizer.cpp
  src/ModStore.cpp
  src/PreBootLauncher.cpp
)

target_link_libraries(${PROJECT_NAME}
  vita2d
  SDL2
  vorbisfile
  vorbis
  ogg
  png
  jpeg
  freetype bz2
  z
  tinyxml2
  m
  pthread
  SceDisplay_stub
  SceGxm_stub
  SceAppMgr_stub
  SceSysmodule_stub
  SceCtrl_stub
  ScePgf_stub
  ScePvf_stub
  SceCommonDialog_stub
  SceAudio_stub
  SceAudioIn_stub
  ScePower_stub
  SceHid_stub
  SceMotion_stub
  SceTouch_stub
  SceNet_stub
  SceNetCtl_stub
  SceSsl_stub
  SceHttp_stub
)

# Trova e includi tutti i file in assets/ nel pacchetto VPK
file(GLOB_RECURSE ASSET_FILES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} assets/*)
set(VPK_FILES)
foreach(ASSET ${ASSET_FILES})
  list(APPEND VPK_FILES ${CMAKE_CURRENT_SOURCE_DIR}/${ASSET} ${ASSET})
endforeach()

vita_create_self(${PROJECT_NAME}.self ${PROJECT_NAME} UNSAFE)

vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} ${PROJECT_NAME}.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
  FILE ${VPK_FILES}
)