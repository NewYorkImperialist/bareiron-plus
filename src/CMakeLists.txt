# This file is meant for use with ESP-IDF or PlatformIO.
# Compilation for other platforms must be done manually.

FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.*)

idf_component_register(SRCS ${app_sources}
  PRIV_REQUIRES esp_wifi nvs_flash esp_timer esp_netif esp_wireguard joltwallet__littlefs mbedtls
  INCLUDE_DIRS ".")

# Flash budget: source files that never run in a hot path (commands,
# advancements, saving, the dragon fight, villagers, crafting...) are built
# for size (-Os) instead of the project's -O2. Worldgen, noise, chunk and
# packet sending, mobs and the server tick stay -O2. Empty the list to
# build everything at -O2.
set(BAREIRON_SIZE_OPT_FILES
  vanilla.c dragon.c serialize.c explosion.c crafting.c villager.c villager_data.c
  command_data.c endfight.c portal.c stronghold.c throwables.c tools.c dimension.c
  recover.c drops.c)
foreach(f ${BAREIRON_SIZE_OPT_FILES})
  set_source_files_properties(${CMAKE_SOURCE_DIR}/src/${f} PROPERTIES COMPILE_OPTIONS "-Os")
endforeach()
