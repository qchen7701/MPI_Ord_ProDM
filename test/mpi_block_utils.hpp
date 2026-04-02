#ifndef PRODM_TEST_MPI_BLOCK_UTILS_HPP
#define PRODM_TEST_MPI_BLOCK_UTILS_HPP

#include <mpi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace prodm_test {

struct BlockDecomposition {
    std::vector<uint32_t> global_dims;
    std::vector<uint32_t> proc_dims;
    std::vector<uint32_t> coords;
    std::vector<uint32_t> local_dims;
    std::vector<uint32_t> starts;
    size_t local_elems = 0;
};

static inline size_t prod_dims(const std::vector<uint32_t>& dims, int start_idx = 0) {
    size_t p = 1;
    for (int i = start_idx; i < static_cast<int>(dims.size()); ++i) {
        p *= static_cast<size_t>(dims[i]);
    }
    return p;
}

static inline std::vector<uint32_t> compute_coords(int rank, const std::vector<uint32_t>& proc_dims) {
    std::vector<uint32_t> coords(proc_dims.size(), 0);
    int remaining = rank;
    for (int d = static_cast<int>(proc_dims.size()) - 1; d >= 0; --d) {
        const int dim = static_cast<int>(proc_dims[d]);
        coords[d] = static_cast<uint32_t>(remaining % dim);
        remaining /= dim;
    }
    return coords;
}

static inline BlockDecomposition decompose_blocks(const std::vector<uint32_t>& global_dims,
                                                  int rank,
                                                  int nprocs) {
    BlockDecomposition layout;
    layout.global_dims = global_dims;

    std::vector<int> mpi_proc_dims(global_dims.size(), 0);
    if (MPI_Dims_create(nprocs, static_cast<int>(global_dims.size()), mpi_proc_dims.data()) != MPI_SUCCESS) {
        std::cerr << "MPI_Dims_create failed for " << nprocs << " ranks and "
                  << global_dims.size() << " dimensions\n";
        MPI_Abort(MPI_COMM_WORLD, 10);
    }

    layout.proc_dims.resize(global_dims.size());
    for (size_t d = 0; d < global_dims.size(); ++d) {
        layout.proc_dims[d] = static_cast<uint32_t>(mpi_proc_dims[d]);
    }
    layout.coords = compute_coords(rank, layout.proc_dims);
    layout.local_dims.resize(global_dims.size(), 0);
    layout.starts.resize(global_dims.size(), 0);

    for (size_t d = 0; d < global_dims.size(); ++d) {
        const uint32_t base = global_dims[d] / layout.proc_dims[d];
        const uint32_t rem = global_dims[d] % layout.proc_dims[d];
        const uint32_t coord = layout.coords[d];
        layout.local_dims[d] = base + (coord < rem ? 1U : 0U);
        layout.starts[d] = coord * base + std::min(coord, rem);
    }
    layout.local_elems = prod_dims(layout.local_dims);
    return layout;
}

static inline void validate_nonempty_block(const BlockDecomposition& layout, int rank) {
    for (size_t d = 0; d < layout.local_dims.size(); ++d) {
        if (layout.local_dims[d] == 0) {
            std::cerr << "[rank " << rank << "] zero-sized local block on dimension " << d
                      << " with global_dim=" << layout.global_dims[d]
                      << " and proc_dim=" << layout.proc_dims[d] << "\n";
            MPI_Abort(MPI_COMM_WORLD, 11);
        }
    }
}

static inline std::vector<int> to_mpi_ints(const std::vector<uint32_t>& dims) {
    std::vector<int> result(dims.size(), 0);
    for (size_t i = 0; i < dims.size(); ++i) {
        result[i] = static_cast<int>(dims[i]);
    }
    return result;
}

template <class T>
inline MPI_Datatype mpi_datatype();

template <>
inline MPI_Datatype mpi_datatype<float>() {
    return MPI_FLOAT;
}

template <>
inline MPI_Datatype mpi_datatype<double>() {
    return MPI_DOUBLE;
}

template <class T>
static inline std::vector<T> read_block_data_mpi(const std::string& input_file,
                                                 const BlockDecomposition& layout) {
    std::vector<T> local_data(layout.local_elems);
    MPI_File input;
    if (MPI_File_open(MPI_COMM_WORLD, input_file.c_str(), MPI_MODE_RDONLY, MPI_INFO_NULL, &input) != MPI_SUCCESS) {
        std::cerr << "Failed to open input file with MPI-IO: " << input_file << "\n";
        MPI_Abort(MPI_COMM_WORLD, 12);
    }

    MPI_Datatype filetype;
    const std::vector<int> gsizes = to_mpi_ints(layout.global_dims);
    const std::vector<int> lsizes = to_mpi_ints(layout.local_dims);
    const std::vector<int> starts = to_mpi_ints(layout.starts);
    MPI_Type_create_subarray(static_cast<int>(layout.global_dims.size()),
                             gsizes.data(),
                             lsizes.data(),
                             starts.data(),
                             MPI_ORDER_C,
                             mpi_datatype<T>(),
                             &filetype);
    MPI_Type_commit(&filetype);

    MPI_File_set_view(input, 0, mpi_datatype<T>(), filetype, const_cast<char*>("native"), MPI_INFO_NULL);
    const MPI_Count local_count = static_cast<MPI_Count>(layout.local_elems);
    MPI_File_read_all(input, local_data.data(), local_count, mpi_datatype<T>(), MPI_STATUS_IGNORE);

    MPI_Type_free(&filetype);
    MPI_File_close(&input);
    return local_data;
}

static inline void print_layout_summary(const BlockDecomposition& layout,
                                        int rank,
                                        const std::string& label) {
    std::cout << "[rank " << rank << "] " << label << " proc_grid=";
    for (size_t i = 0; i < layout.proc_dims.size(); ++i) {
        std::cout << layout.proc_dims[i] << (i + 1 == layout.proc_dims.size() ? "" : "x");
    }
    std::cout << " coords=";
    for (size_t i = 0; i < layout.coords.size(); ++i) {
        std::cout << layout.coords[i] << (i + 1 == layout.coords.size() ? "" : ",");
    }
    std::cout << " starts=";
    for (size_t i = 0; i < layout.starts.size(); ++i) {
        std::cout << layout.starts[i] << (i + 1 == layout.starts.size() ? "" : ",");
    }
    std::cout << " local_dims=";
    for (size_t i = 0; i < layout.local_dims.size(); ++i) {
        std::cout << layout.local_dims[i] << (i + 1 == layout.local_dims.size() ? "" : "x");
    }
    std::cout << " local_elems=" << layout.local_elems << "\n";
}

}  // namespace prodm_test

#endif
