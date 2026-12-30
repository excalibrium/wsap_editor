set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)

# Let the linker discard unused code and data from static libraries.
set(VCPKG_C_FLAGS "-Gy -Gw")
set(VCPKG_CXX_FLAGS "-Gy -Gw -Zc:inline")
