# arduinoWebSockets (Links2004), vendored from PlatformIO's libdeps so the
# shared CrossPointWebServer (WebDAV upload / plugin runner) builds under IDF.
file(GLOB WEBSOCKETS_SRCS "src/*.cpp")
idf_component_register(SRCS ${WEBSOCKETS_SRCS} INCLUDE_DIRS "src")
