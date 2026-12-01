cmake_minimum_required(VERSION 3.16)
# Облік повідомлень - спільний з STM32-версією, лежить у ../common.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../common")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sensor_queue)
