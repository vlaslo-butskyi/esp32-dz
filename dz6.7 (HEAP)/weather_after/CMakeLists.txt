cmake_minimum_required(VERSION 3.16)
# Буфер вимірів і статистика - у ../common, з тестами на ПК.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../common")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(weather_after)
