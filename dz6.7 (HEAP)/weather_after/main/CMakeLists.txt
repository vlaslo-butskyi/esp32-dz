idf_component_register(SRCS "main.c")
# Суворіші попередження, як у коді заняття 6.7.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wextra -Wshadow -Wstrict-prototypes)
