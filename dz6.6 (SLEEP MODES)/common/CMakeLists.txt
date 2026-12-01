# Спільний код ДЗ 6.6 як компонент ESP-IDF. Нативна збірка forest_logger додає цю папку
# через EXTRA_COMPONENT_DIRS, збірка через PlatformIO - через src/CMakeLists.txt.
idf_component_register(SRCS "logbook.c" "schedule.c" "link_proto.c" INCLUDE_DIRS ".")
