idf_component_register(SRCS "main.c")
# Порада з README умови: суворіші попередження показують частину проблем ще при збірці.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wextra -Wshadow)
