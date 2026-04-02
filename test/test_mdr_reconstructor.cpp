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
#include "MDR/Reconstructor/Reconstructor.hpp"

using namespace std;

static inline string add_rank_suffix(const string& path, int rank) {
    std::ostringstream oss;
    oss << path << ".rank" << std::setw(4) << std::setfill('0') << rank;
    return oss.str();
}

static inline string resolve_input_path(const string& path_like, const string& fallback_name) {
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
         << " <input_file> <num_tolerance> <tolerance...> <num_dims> <dims...>"
         << " <metadata_path> <tier1_path> <tier2_path> <tier3_path>\n";
}

struct ErrorSummary {
    double max_abs_error = 0.0;
    double mse_sum = 0.0;
    double value_min = 0.0;
    double value_max = 0.0;
    uint64_t count = 0;
};

static ErrorSummary evaluate_local_error(const vector<float>& original, const float* reconstructed) {
    ErrorSummary summary;
    summary.count = original.size();
    if (original.empty()) {
        return summary;
    }
    summary.value_min = reconstructed[0];
    summary.value_max = reconstructed[0];
    for (size_t i = 0; i < original.size(); ++i) {
        const double recon = reconstructed[i];
        const double err = fabs(static_cast<double>(original[i]) - recon);
        summary.max_abs_error = std::max(summary.max_abs_error, err);
        summary.mse_sum += err * err;
        summary.value_min = std::min(summary.value_min, recon);
        summary.value_max = std::max(summary.value_max, recon);
    }
    return summary;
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
    int num_tolerance = atoi(argv[argid++]);
    if (num_tolerance <= 0) {
        usage(argv[0], rank);
        MPI_Finalize();
        return 1;
    }

    vector<double> tolerances(num_tolerance, 0.0);
    for (int i = 0; i < num_tolerance; ++i) {
        tolerances[i] = atof(argv[argid++]);
    }

    int num_dims = atoi(argv[argid++]);
    const int required_argc = 1 + 3 + num_tolerance + num_dims + 4;
    if (argc < required_argc) {
        usage(argv[0], rank);
        MPI_Finalize();
        return 1;
    }

    vector<uint32_t> global_dims(num_dims, 0);
    for (int i = 0; i < num_dims; ++i) {
        global_dims[i] = static_cast<uint32_t>(atoi(argv[argid++]));
    }

    string metadata_base = resolve_input_path(string(argv[argid++]), "metadata.bin");
    string tier1_base = resolve_input_path(string(argv[argid++]), "tier1.bin");
    string tier2_base = resolve_input_path(string(argv[argid++]), "tier2.bin");
    string tier3_base = resolve_input_path(string(argv[argid++]), "tier3.bin");

    using T = float;
    using T_stream = uint32_t;

    const auto layout = prodm_test::decompose_blocks(global_dims, rank, nprocs);
    prodm_test::validate_nonempty_block(layout, rank);
    const size_t local_elems = layout.local_elems;
    vector<T> original = prodm_test::read_block_data_mpi<T>(input_file, layout);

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
    auto retriever = MDR::TieredOrderedFileRetriever(metadata_file, data_files);
    auto estimator = MDR::MaxErrorEstimatorHB<T>();
    auto interpreter = MDR::SignExcludeGreedyBasedSizeInterpreter<MDR::MaxErrorEstimatorHB<T>>(estimator);

    auto reconstructor = MDR::ComposedReconstructor<T,
                                                    decltype(decomposer),
                                                    decltype(interleaver),
                                                    decltype(encoder),
                                                    decltype(compressor),
                                                    decltype(interpreter),
                                                    decltype(estimator),
                                                    decltype(retriever)>(
        decomposer, interleaver, encoder, compressor, interpreter, retriever);

    reconstructor.load_metadata();

    for (double tolerance : tolerances) {
        MDR::TieredOrderedFileRetriever::reset_io_stats();
        MPI_Barrier(MPI_COMM_WORLD);
        const double t0 = MPI_Wtime();
        T* reconstructed = reconstructor.progressive_reconstruct(tolerance, -1);
        const double t1 = MPI_Wtime();

        ErrorSummary local = evaluate_local_error(original, reconstructed);
        const auto io_stats = MDR::TieredOrderedFileRetriever::get_accum_io_stats();
        uint64_t local_tier1_bytes = io_stats.bytes_tier1;
        uint64_t local_tier2_bytes = io_stats.bytes_tier2;
        uint64_t local_tier3_bytes = io_stats.bytes_tier3;
        uint64_t global_tier1_bytes = 0;
        uint64_t global_tier2_bytes = 0;
        uint64_t global_tier3_bytes = 0;


        double global_max_error = 0.0;
        double global_mse_sum = 0.0;
        double global_min = 0.0;
        double global_max = 0.0;
        uint64_t global_count = 0;
        size_t local_retrieved = reconstructor.get_retrieved_size();
        uint64_t global_retrieved = 0;
        double local_total_time = t1 - t0;
        double local_retrieval_time = io_stats.sec_total;
        double local_compute_time = std::max(0.0, local_total_time - local_retrieval_time);
        double max_total_time = 0.0;
        double sum_total_time = 0.0;
        double max_retrieval_time = 0.0;
        double sum_retrieval_time = 0.0;
        double max_compute_time = 0.0;
        double sum_compute_time = 0.0;

        MPI_Reduce(&local.max_abs_error, &global_max_error, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local.mse_sum, &global_mse_sum, 1, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local.value_min, &global_min, 1, MPI_DOUBLE, MPI_MIN, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local.value_max, &global_max, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local.count, &global_count, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_retrieved, &global_retrieved, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_tier1_bytes, &global_tier1_bytes, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_tier2_bytes, &global_tier2_bytes, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_tier3_bytes, &global_tier3_bytes, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, 0, MPI_COMM_WORLD);

        MPI_Reduce(&local_total_time, &max_total_time, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_total_time, &sum_total_time, 1, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_retrieval_time, &max_retrieval_time, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_retrieval_time, &sum_retrieval_time, 1, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_compute_time, &max_compute_time, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
        MPI_Reduce(&local_compute_time, &sum_compute_time, 1, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);

        prodm_test::print_layout_summary(layout, rank, "reconstruct");
        cout << "[rank " << rank << "]"
             << " tolerance=" << tolerance
             << " compute_time=" << local_compute_time
             << "s retrieval_time=" << local_retrieval_time
             << "s total_time=" << local_total_time
             << "s retrieved=" << local_retrieved
             << " tier1_bytes=" << local_tier1_bytes
             << " tier2_bytes=" << local_tier2_bytes
             << " tier3_bytes=" << local_tier3_bytes << "\n";


        if (rank == 0) {
            const double global_mse = global_count ? (global_mse_sum / static_cast<double>(global_count)) : 0.0;
            cout << "[MPI] tolerance=" << tolerance
                 << " compute_avg=" << (sum_compute_time / nprocs)
                 << "s compute_max=" << max_compute_time
                 << "s retrieval_avg=" << (sum_retrieval_time / nprocs)
                 << "s retrieval_max=" << max_retrieval_time
                 << "s total_avg=" << (sum_total_time / nprocs)
                 << "s total_max=" << max_total_time
                 << "s retrieved_total=" << global_retrieved
                 << " tier1_total=" << global_tier1_bytes
                 << " tier2_total=" << global_tier2_bytes
                 << " tier3_total=" << global_tier3_bytes

                 << " max_abs_error=" << global_max_error
                 << " mse=" << global_mse
                 << " value_range=[" << global_min << ", " << global_max << "]\n";
        }
    }

    MPI_Finalize();
    return 0;
}
