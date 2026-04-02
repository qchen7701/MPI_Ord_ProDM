#include <mpi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "mpi_block_utils.hpp"
#include "utils.hpp"
#include "MDR/Refactor/Refactor.hpp"

using namespace std;

static bool negabinary = true;

static inline string add_rank_suffix(const string& path, int rank) {
    std::ostringstream oss;
    oss << path << ".rank" << std::setw(4) << std::setfill('0') << rank;
    return oss.str();
}

static inline string resolve_output_path(const string& path_like, const string& fallback_name) {
    std::filesystem::path path(path_like);
    if (path_like.empty()) {
        return fallback_name;
    }
    if (path_like.back() == '/' || path_like.back() == '\\' || std::filesystem::is_directory(path)) {
        return (path / fallback_name).string();
    }
    return path_like;
}

static void usage(const char* prog, int rank) {
    if (rank != 0) {
        return;
    }
    cerr << "Usage:\n  mpirun -np <P> " << prog
         << " <input_file> <target_level> <num_bitplanes> <num_dims> <dims...>"
         << " <metadata_path> <tier1_path> <tier2_path> <tier3_path>"
         << " <tier1_budget> <tier2_budget>\n";
}

int main(int argc, char** argv) {
    MPI_Init(&argc, &argv);

    int rank = 0;
    int nprocs = 1;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &nprocs);

    if (argc < 10) {
        usage(argv[0], rank);
        MPI_Finalize();
        return 1;
    }

    int argid = 1;
    string input_file = argv[argid++];
    int target_level = atoi(argv[argid++]);
    int num_bitplanes = atoi(argv[argid++]);
    if (num_bitplanes % 2 == 1) {
        num_bitplanes += 1;
        if (rank == 0) {
            cout << "Change to " << num_bitplanes
                 << " bitplanes for simplicity of negabinary encoding\n";
        }
    }

    int num_dims = atoi(argv[argid++]);
    const int required_argc = 1 + 4 + num_dims + 6;
    if (argc < required_argc) {
        usage(argv[0], rank);
        MPI_Finalize();
        return 1;
    }

    vector<uint32_t> dims(num_dims, 0);
    for (int i = 0; i < num_dims; ++i) {
        dims[i] = static_cast<uint32_t>(atoi(argv[argid++]));
    }

    string metadata_base = resolve_output_path(string(argv[argid++]), "metadata.bin");
    string tier1_base = resolve_output_path(string(argv[argid++]), "tier1.bin");
    string tier2_base = resolve_output_path(string(argv[argid++]), "tier2.bin");
    string tier3_base = resolve_output_path(string(argv[argid++]), "tier3.bin");
    uint32_t tier1_budget = static_cast<uint32_t>(strtoul(argv[argid++], nullptr, 10));
    uint32_t tier2_budget = static_cast<uint32_t>(strtoul(argv[argid++], nullptr, 10));

    using T = float;
    using T_stream = uint32_t;
    if (num_bitplanes > 32) {
        num_bitplanes = 32;
        if (rank == 0) {
            cout << "Only less than 32 bitplanes are supported for single-precision floating point\n";
        }
    }

    const auto layout = prodm_test::decompose_blocks(dims, rank, nprocs);
    prodm_test::validate_nonempty_block(layout, rank);
    const vector<uint32_t> local_dims = layout.local_dims;
    const size_t local_elems = layout.local_elems;
    const uint32_t local_min_dim = *std::min_element(local_dims.begin(), local_dims.end());
    const int local_max_level = static_cast<int>(std::log2(local_min_dim)) - 1;
    if (target_level > local_max_level) {
        cerr << "[rank " << rank << "] target_level=" << target_level
             << " exceeds local_max_level=" << local_max_level
             << " for local dims ";
        for (auto dim : local_dims) {
            cerr << dim << " ";
        }
        cerr << "\n";
        MPI_Abort(MPI_COMM_WORLD, 5);
    }
    vector<T> local_data = prodm_test::read_block_data_mpi<T>(input_file, layout);

    const string metadata_file = add_rank_suffix(metadata_base, rank);
    const vector<string> data_files = {
        add_rank_suffix(tier1_base, rank),
        add_rank_suffix(tier2_base, rank),
        add_rank_suffix(tier3_base, rank)
    };

    auto decomposer = MDR::MGARDHierarchicalDecomposer<T>();
    auto interleaver = MDR::DirectInterleaver<T>();
    auto encoder = MDR::NegaBinaryBPEncoder<T, T_stream>();
    auto compressor = MDR::AdaptiveLevelCompressor(64);
    auto collector = MDR::SquaredErrorCollector<T>();
    auto estimator = MDR::MaxErrorEstimatorHB<T>();
    auto writer = MDR::TieredOrderedFileWriter(metadata_file, data_files, tier1_budget, tier2_budget);

    auto refactor = MDR::OrderedRefactor<T,
                                         decltype(decomposer),
                                         decltype(interleaver),
                                         decltype(encoder),
                                         decltype(compressor),
                                         decltype(collector),
                                         decltype(estimator),
                                         decltype(writer)>(
        decomposer, interleaver, encoder, compressor, collector, estimator, writer);
    refactor.negabinary = negabinary;

    MDR::TieredOrderedFileWriter::reset_io_stats();
    MPI_Barrier(MPI_COMM_WORLD);
    const double t0 = MPI_Wtime();
    refactor.refactor(local_data.data(), local_dims, target_level, num_bitplanes);
    const double t1 = MPI_Wtime();

    const auto io_stats = MDR::TieredOrderedFileWriter::get_accum_io_stats();
    const double local_total_time = t1 - t0;
    const double local_write_time = io_stats.sec_total;
    const double local_refactor_time = std::max(0.0, local_total_time - local_write_time);

    double max_total_time = 0.0;
    double sum_total_time = 0.0;
    double max_write_time = 0.0;
    double sum_write_time = 0.0;
    double max_refactor_time = 0.0;
    double sum_refactor_time = 0.0;
    MPI_Reduce(&local_total_time, &max_total_time, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
    MPI_Reduce(&local_total_time, &sum_total_time, 1, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);
    MPI_Reduce(&local_write_time, &max_write_time, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
    MPI_Reduce(&local_write_time, &sum_write_time, 1, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);
    MPI_Reduce(&local_refactor_time, &max_refactor_time, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
    MPI_Reduce(&local_refactor_time, &sum_refactor_time, 1, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);

    prodm_test::print_layout_summary(layout, rank, "refactor");
    cout << "[rank " << rank << "] local_elems=" << local_elems
         << " refactor_time=" << local_refactor_time
         << "s write_time=" << local_write_time
         << "s total_time=" << local_total_time << "s\n";

    if (rank == 0) {
        cout << "[MPI] refactor avg=" << (sum_refactor_time / nprocs)
             << "s max=" << max_refactor_time << "s\n";
        cout << "[MPI] write avg=" << (sum_write_time / nprocs)
             << "s max=" << max_write_time << "s\n";
        cout << "[MPI] total avg=" << (sum_total_time / nprocs)
             << "s max=" << max_total_time << "s\n";
        cout << "[MPI] output files are rank-suffixed per block, for example:\n";
        cout << "  " << add_rank_suffix(metadata_base, 0) << "\n";
    }

    MPI_Finalize();
    return 0;
}
