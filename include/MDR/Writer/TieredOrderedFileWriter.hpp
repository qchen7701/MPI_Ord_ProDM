#ifndef _MDR_TIERED_ORDERED_FILE_WRITER_HPP
#define _MDR_TIERED_ORDERED_FILE_WRITER_HPP

#include "WriterInterface.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace MDR {
    class TieredOrderedFileWriter : public concepts::WriterInterface {
    public:
        struct IOStats {
            IOStats()
                : bytes_metadata(0),
                  bytes_tier1(0),
                  bytes_tier2(0),
                  bytes_tier3(0),
                  bytes_total(0),
                  sec_metadata(0.0),
                  sec_tier1(0.0),
                  sec_tier2(0.0),
                  sec_tier3(0.0),
                  sec_total(0.0) {}
            uint64_t bytes_metadata;
            uint64_t bytes_tier1;
            uint64_t bytes_tier2;
            uint64_t bytes_tier3;
            uint64_t bytes_total;
            double sec_metadata;
            double sec_tier1;
            double sec_tier2;
            double sec_tier3;
            double sec_total;
        };

        TieredOrderedFileWriter(const std::string& metadata_file,
                                const std::vector<std::string>& data_files,
                                uint32_t level1_budget,
                                uint32_t level2_budget)
            : metadata_file(metadata_file),
              data_files(data_files),
              level1_budget(level1_budget),
              level2_budget(level2_budget) {}

        uint32_t write_components(uint8_t const * data, uint32_t size) const {
            if (data_files.size() != 3) {
                std::cerr << "TieredOrderedFileWriter requires exactly 3 output files." << std::endl;
                exit(-1);
            }

            const uint32_t tier1_size = std::min(level1_budget, size);
            const uint32_t remaining_after_tier1 = size - tier1_size;
            const uint32_t tier2_size = std::min(level2_budget, remaining_after_tier1);
            const uint32_t tier3_size = remaining_after_tier1 - tier2_size;

            const double sec_tier1 = write_file(data_files[0], data, tier1_size);
            const double sec_tier2 = write_file(data_files[1], data + tier1_size, tier2_size);
            const double sec_tier3 = write_file(data_files[2], data + tier1_size + tier2_size, tier3_size);

            accumulated_io_stats.bytes_tier1 += tier1_size;
            accumulated_io_stats.bytes_tier2 += tier2_size;
            accumulated_io_stats.bytes_tier3 += tier3_size;
            accumulated_io_stats.bytes_total += static_cast<uint64_t>(size);
            accumulated_io_stats.sec_tier1 += sec_tier1;
            accumulated_io_stats.sec_tier2 += sec_tier2;
            accumulated_io_stats.sec_tier3 += sec_tier3;
            accumulated_io_stats.sec_total += sec_tier1 + sec_tier2 + sec_tier3;
            return 0;
        }

        std::vector<uint32_t> write_level_components(const std::vector<std::vector<uint8_t*>>& level_components,
                                                     const std::vector<std::vector<uint32_t>>& level_sizes) const {
            std::vector<uint32_t> level_num;
            uint32_t total_size = 0;
            for (size_t i = 0; i < level_sizes.size(); ++i) {
                uint32_t level_total_size = 0;
                for (size_t j = 0; j < level_sizes[i].size(); ++j) {
                    level_total_size += level_sizes[i][j];
                }
                total_size += level_total_size;
                level_num.push_back(1);
            }

            uint8_t* concated_data = static_cast<uint8_t*>(std::malloc(total_size));
            if (!concated_data) {
                std::cerr << "Failed to allocate concatenated tiered output buffer." << std::endl;
                exit(-1);
            }

            uint8_t* pos = concated_data;
            for (size_t i = 0; i < level_components.size(); ++i) {
                for (size_t j = 0; j < level_components[i].size(); ++j) {
                    std::memcpy(pos, level_components[i][j], level_sizes[i][j]);
                    pos += level_sizes[i][j];
                }
            }

            write_components(concated_data, total_size);
            std::free(concated_data);
            return level_num;
        }

        void write_metadata(uint8_t const * metadata, uint32_t size) const {
            const double sec_metadata = write_file(metadata_file, metadata, size);
            accumulated_io_stats.bytes_metadata += size;
            accumulated_io_stats.bytes_total += size;
            accumulated_io_stats.sec_metadata += sec_metadata;
            accumulated_io_stats.sec_total += sec_metadata;
        }

        ~TieredOrderedFileWriter(){}

        static void reset_io_stats() {
            accumulated_io_stats = IOStats{};
        }

        static IOStats get_accum_io_stats() {
            return accumulated_io_stats;
        }

        void print() const {
            std::cout << "Tiered ordered file writer." << std::endl;
        }

    private:
        static void ensure_parent_dir(const std::string& file_path) {
            std::filesystem::path path(file_path);
            if (path.has_parent_path()) {
                std::filesystem::create_directories(path.parent_path());
            }
        }

        static double write_file(const std::string& file_path, uint8_t const * data, uint32_t size) {
            const auto start = std::chrono::steady_clock::now();
            ensure_parent_dir(file_path);
            FILE * file = fopen(file_path.c_str(), "wb");
            fwrite(data, 1, size, file);
            fclose(file);
            const auto end = std::chrono::steady_clock::now();
            return std::chrono::duration<double>(end - start).count();
        }

        static inline IOStats accumulated_io_stats{};
        std::string metadata_file;
        std::vector<std::string> data_files;
        uint32_t level1_budget;
        uint32_t level2_budget;
    };
}

#endif
