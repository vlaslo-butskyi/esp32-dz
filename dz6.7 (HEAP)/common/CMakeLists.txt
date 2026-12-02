# Спільний код ДЗ 6.7 як компонент ESP-IDF. Нативна збірка weather_after додає цю папку
# через EXTRA_COMPONENT_DIRS, збірка через PlatformIO - через src/CMakeLists.txt.
idf_component_register(SRCS "samples.c" INCLUDE_DIRS ".")
