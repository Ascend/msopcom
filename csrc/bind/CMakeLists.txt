file(GLOB OPPROF_SRC BindOpprof.cpp)
list(SORT OPPROF_SRC)
target_sources(msopprof_injection PRIVATE ${OPPROF_SRC})

file(GLOB SANITIZER_SRC BindSanitizer.cpp BindHcclSanitizer.cpp)
list(SORT SANITIZER_SRC)
target_sources(mssanitizer_injection PRIVATE ${SANITIZER_SRC})

# 强制重置入口与单测共用同一实现，覆盖实际 hook 的分层屏蔽和后处理。
target_sources(mssanitizer_injection PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/BindDeviceResetForce.cpp)
target_sources(injection_test_obj PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/BindDeviceResetForce.cpp)
