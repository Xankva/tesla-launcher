# TeslaLauncher Cloud Synchronization Module

set(TESLA_SOURCES
    TeslaAccount.cpp
    TeslaDevice.cpp
    TeslaAuthManager.cpp
    TeslaValidator.cpp
    TeslaPlaytimeSync.cpp
    TeslaPlatform.cpp
)

set(TESLA_HEADERS
    TeslaAccount.h
    TeslaDevice.h
    TeslaAuthManager.h
    TeslaValidator.h
    TeslaPlaytimeSync.h
    TeslaPlatform.h
    TeslaUtils.h
)

add_library(TeslaCloud STATIC
    ${TESLA_SOURCES}
    ${TESLA_HEADERS}
)

target_link_libraries(TeslaCloud
    Qt${QT_VERSION_MAJOR}::Core
    Qt${QT_VERSION_MAJOR}::Network
)

target_include_directories(TeslaCloud
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

# Enable Qt MOC for this target
set_target_properties(TeslaCloud PROPERTIES
    AUTOMOC ON
    AUTOUIC ON
    AUTORCC ON
)

# Add to main launcher target
target_link_libraries(Launcher PRIVATE TeslaCloud)