find_package(MPI REQUIRED)

function(add_my_executable target source)
    add_executable(${target} ${source})
    target_include_directories(${target} PRIVATE ${MGARDx_INCLUDES} ${SZ3_INCLUDES} ${ZSTD_INCLUDES})
    target_link_libraries(${target} ${PROJECT_NAME} ${SZ3_LIB} ${ZSTD_LIB})
endfunction()

function(add_my_mpi_executable target source)
    add_executable(${target} ${source})
    target_include_directories(${target} PRIVATE ${MGARDx_INCLUDES} ${SZ3_INCLUDES} ${ZSTD_INCLUDES} ${MPI_INCLUDE_PATH})
    target_link_libraries(${target} ${PROJECT_NAME} ${SZ3_LIB} ${ZSTD_LIB} MPI::MPI_CXX)
endfunction()

add_my_mpi_executable(test_mdr_refactor test_mdr_refactor.cpp)
add_my_mpi_executable(test_mdr_reconstructor test_mdr_reconstructor.cpp)
add_my_executable(test_pdr_refactor test_pdr_refactor.cpp)
add_my_executable(test_pdr_reconstructor test_pdr_reconstructor.cpp)

add_my_mpi_executable(test_ord_refactor test_ord_refactor.cpp)
add_my_mpi_executable(test_ord_reconstructor test_ord_reconstructor.cpp)

add_my_executable(test_ord_buffer test_ord_buffer.cpp)
