#ifndef _MDR_TIERED_ORDERED_FILE_RETRIEVER_HPP
#define _MDR_TIERED_ORDERED_FILE_RETRIEVER_HPP

#include "RetrieverInterface.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace MDR {

    class TieredOrderedFileRetriever : public concepts::RetrieverInterface {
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

        TieredOrderedFileRetriever(const std::string& metadata_file,
                                   const std::vector<std::string>& data_files)
            : metadata_file(metadata_file),
              data_files(data_files),
              current_file_index(0),
              components(nullptr),
              total_retrieved_size(0) {}

        uint8_t* retrieve_components(uint32_t retrieve_size) {
            if (data_files.size() != 3) {
                std::cerr << "TieredOrderedFileRetriever requires exactly 3 input files." << std::endl;
                return nullptr;
            }

            uint8_t* buffer = static_cast<uint8_t*>(std::malloc(retrieve_size));
            if (!buffer) {
                std::cerr << "Failed to allocate buffer in retrieve_components" << std::endl;
                return nullptr;
            }

            uint32_t remaining = retrieve_size;
            uint8_t* dst = buffer;
            size_t total_read = 0;

            while (remaining > 0 && current_file_index < data_files.size()) {
                const size_t file_index = current_file_index;
                FILE* file = fopen(data_files[file_index].c_str(), "rb");
                if (!file) {
                    std::cerr << "Failed to open data file: " << data_files[file_index] << std::endl;
                    std::free(buffer);
                    return nullptr;
                }

                if (fseek(file, 0, SEEK_END) != 0) {
                    std::cerr << "Errors in fseek while checking file size" << std::endl;
                    fclose(file);
                    std::free(buffer);
                    return nullptr;
                }
                const long file_size = ftell(file);
                const long file_offset = static_cast<long>(file_offsets[file_index]);
                if (file_offset > file_size) {
                    std::cerr << "Offset exceeds file size for " << data_files[file_index] << std::endl;
                    fclose(file);
                    std::free(buffer);
                    return nullptr;
                }
                rewind(file);
                const auto read_start = std::chrono::steady_clock::now();
                if (fseek(file, file_offset, SEEK_SET) != 0) {
                    std::cerr << "Errors in fseek while retrieving from file" << std::endl;
                    fclose(file);
                    std::free(buffer);
                    return nullptr;
                }

                const uint32_t available_in_file = static_cast<uint32_t>(file_size - file_offset);
                const uint32_t bytes_to_read = std::min(remaining, available_in_file);
                const size_t read_bytes = std::fread(dst, sizeof(uint8_t), bytes_to_read, file);
                fclose(file);
                const auto read_end = std::chrono::steady_clock::now();
                const double read_sec = std::chrono::duration<double>(read_end - read_start).count();

                file_offsets[file_index] += static_cast<uint32_t>(read_bytes);
                dst += read_bytes;
                remaining -= static_cast<uint32_t>(read_bytes);
                total_read += read_bytes;
                add_tier_stats(file_index, read_bytes, read_sec);

                if (file_offsets[file_index] >= static_cast<uint32_t>(file_size)) {
                    current_file_index += 1;
                }

                if (read_bytes < bytes_to_read) {
                    std::cerr << "Warning: requested " << bytes_to_read
                              << " bytes but only read " << read_bytes
                              << " bytes from " << data_files[file_index]
                              << "." << std::endl;
                    break;
                }

                if (bytes_to_read == 0) {
                    current_file_index += 1;
                }
            }

            if (total_read != retrieve_size) {
                std::cerr << "Warning: requested " << retrieve_size
                          << " bytes but only read " << total_read << " bytes in total." << std::endl;
            }

            components = buffer;
            total_retrieved_size += total_read;
            return buffer;
        }

        std::vector<std::vector<const uint8_t*>> retrieve_level_components(
            const std::vector<std::vector<uint32_t>>& level_sizes,
            const std::vector<uint32_t>& retrieve_sizes,
            const std::vector<uint8_t>& prev_level_num_bitplanes,
            const std::vector<uint8_t>& level_num_bitplanes) {
            release();
            ensure_level_offsets(level_sizes.size());

            std::vector<uint64_t> level_starts(level_sizes.size(), 0);
            uint64_t cumulative = 0;
            for (size_t i = 0; i < level_sizes.size(); ++i) {
                level_starts[i] = cumulative;
                for (size_t j = 0; j < level_sizes[i].size(); ++j) {
                    cumulative += level_sizes[i][j];
                }
            }

            size_t cumulative_retrieved = 0;
            for (size_t i = 0; i < retrieve_sizes.size(); ++i) {
                const uint32_t bytes_to_read = retrieve_sizes[i];
                uint8_t* buffer = nullptr;
                if (bytes_to_read > 0) {
                    buffer = static_cast<uint8_t*>(std::malloc(bytes_to_read));
                    if (!buffer) {
                        std::cerr << "Failed to allocate buffer in retrieve_level_components" << std::endl;
                        release();
                        return {};
                    }
                    const size_t read_bytes = read_range(level_starts[i] + offsets[i], bytes_to_read, buffer);
                    if (read_bytes != bytes_to_read) {
                        std::cerr << "Warning: requested " << bytes_to_read
                                  << " bytes but only read " << read_bytes
                                  << " bytes for level " << i << "." << std::endl;
                    }
                    offsets[i] += static_cast<uint32_t>(read_bytes);
                    cumulative_retrieved += offsets[i];
                } else {
                    cumulative_retrieved += offsets[i];
                }
                concated_level_components.push_back(buffer);
            }

            total_retrieved_size = cumulative_retrieved;
            return interleave_level_components(level_sizes, prev_level_num_bitplanes, level_num_bitplanes);
        }

        uint8_t* load_metadata() const {
            FILE* file = fopen(metadata_file.c_str(), "rb");
            if (!file) {
                std::cerr << "Failed to open metadata file: " << metadata_file << std::endl;
                return nullptr;
            }
            fseek(file, 0, SEEK_END);
            uint32_t num_bytes = static_cast<uint32_t>(ftell(file));
            rewind(file);

            uint8_t* metadata = static_cast<uint8_t*>(std::malloc(num_bytes));
            if (!metadata) {
                std::cerr << "Failed to allocate metadata buffer" << std::endl;
                fclose(file);
                return nullptr;
            }

            const auto read_start = std::chrono::steady_clock::now();
            size_t read_bytes = std::fread(metadata, 1, num_bytes, file);
            const auto read_end = std::chrono::steady_clock::now();
            if (read_bytes != num_bytes) {
                std::cerr << "Warning: requested " << num_bytes
                          << " bytes of metadata but only read " << read_bytes << " bytes."
                          << std::endl;
            }
            fclose(file);
            const double read_sec = std::chrono::duration<double>(read_end - read_start).count();
            accumulated_io_stats.bytes_metadata += read_bytes;
            accumulated_io_stats.bytes_total += read_bytes;
            accumulated_io_stats.sec_metadata += read_sec;
            accumulated_io_stats.sec_total += read_sec;
            return metadata;
        }

        void release() {
            if (components != nullptr) {
                std::free(components);
                components = nullptr;
            }
            for (size_t i = 0; i < concated_level_components.size(); ++i) {
                std::free(concated_level_components[i]);
            }
            concated_level_components.clear();
        }

        size_t get_retrieved_size() {
            return total_retrieved_size;
        }

        std::vector<uint32_t> get_offsets() {
            return offsets;
        }

        uint32_t get_offset() {
            return static_cast<uint32_t>(total_retrieved_size);
        }

        ~TieredOrderedFileRetriever() {
            release();
        }

        static void reset_io_stats() {
            accumulated_io_stats = IOStats{};
        }

        static IOStats get_accum_io_stats() {
            return accumulated_io_stats;
        }

        void print() const {
            std::cout << "Tiered ordered file retriever." << std::endl;
        }

    private:
        static void add_tier_stats(size_t file_index, size_t read_bytes, double read_sec) {
            if (file_index == 0) {
                accumulated_io_stats.bytes_tier1 += read_bytes;
                accumulated_io_stats.sec_tier1 += read_sec;
            } else if (file_index == 1) {
                accumulated_io_stats.bytes_tier2 += read_bytes;
                accumulated_io_stats.sec_tier2 += read_sec;
            } else if (file_index == 2) {
                accumulated_io_stats.bytes_tier3 += read_bytes;
                accumulated_io_stats.sec_tier3 += read_sec;
            }
            accumulated_io_stats.bytes_total += read_bytes;
            accumulated_io_stats.sec_total += read_sec;
        }

        void ensure_level_offsets(size_t num_levels) {
            if (offsets.size() != num_levels) {
                offsets.assign(num_levels, 0);
            }
        }

        void ensure_tier_sizes() {
            if (tier_sizes_loaded) {
                return;
            }
            tier_sizes.assign(data_files.size(), 0);
            for (size_t i = 0; i < data_files.size(); ++i) {
                if (std::filesystem::exists(data_files[i])) {
                    tier_sizes[i] = std::filesystem::file_size(data_files[i]);
                }
            }
            tier_sizes_loaded = true;
        }

        size_t read_range(uint64_t global_offset, uint32_t bytes_to_read, uint8_t* dst) {
            ensure_tier_sizes();
            uint64_t tier_begin = 0;
            size_t total_read = 0;
            uint32_t remaining = bytes_to_read;
            for (size_t file_index = 0; file_index < data_files.size() && remaining > 0; ++file_index) {
                const uint64_t tier_end = tier_begin + tier_sizes[file_index];
                if (global_offset >= tier_end) {
                    tier_begin = tier_end;
                    continue;
                }
                const uint64_t offset_in_tier = (global_offset > tier_begin) ? (global_offset - tier_begin) : 0;
                const uint64_t available_in_tier = tier_sizes[file_index] - offset_in_tier;
                const uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(remaining, available_in_tier));
                if (chunk > 0) {
                    FILE* file = fopen(data_files[file_index].c_str(), "rb");
                    if (!file) {
                        std::cerr << "Failed to open data file: " << data_files[file_index] << std::endl;
                        return total_read;
                    }
                    const auto read_start = std::chrono::steady_clock::now();
                    if (fseeko(file, static_cast<off_t>(offset_in_tier), SEEK_SET) != 0) {
                        std::cerr << "Errors in fseek while retrieving from file" << std::endl;
                        fclose(file);
                        return total_read;
                    }
                    const size_t read_bytes = std::fread(dst + total_read, sizeof(uint8_t), chunk, file);
                    fclose(file);
                    const auto read_end = std::chrono::steady_clock::now();
                    const double read_sec = std::chrono::duration<double>(read_end - read_start).count();
                    add_tier_stats(file_index, read_bytes, read_sec);
                    total_read += read_bytes;
                    remaining -= static_cast<uint32_t>(read_bytes);
                    global_offset += read_bytes;
                    if (read_bytes < chunk) {
                        break;
                    }
                }
                tier_begin = tier_end;
            }
            return total_read;
        }

        std::vector<std::vector<const uint8_t*>> interleave_level_components(
            const std::vector<std::vector<uint32_t>>& level_sizes,
            const std::vector<uint8_t>& prev_level_num_bitplanes,
            const std::vector<uint8_t>& level_num_bitplanes) {
            std::vector<std::vector<const uint8_t*>> level_components;
            for (size_t i = 0; i < level_num_bitplanes.size(); ++i) {
                const uint8_t* pos = concated_level_components[i];
                std::vector<const uint8_t*> interleaved_level;
                for (int j = prev_level_num_bitplanes[i]; j < level_num_bitplanes[i]; ++j) {
                    interleaved_level.push_back(pos);
                    pos += level_sizes[i][j];
                }
                level_components.push_back(interleaved_level);
            }
            return level_components;
        }

        static inline IOStats accumulated_io_stats{};
        std::string metadata_file;
        std::vector<std::string> data_files;
        std::vector<uint32_t> file_offsets = std::vector<uint32_t>(3, 0);
        std::vector<uint32_t> offsets;
        std::vector<uint8_t*> concated_level_components;
        std::vector<uint64_t> tier_sizes;
        bool tier_sizes_loaded = false;
        size_t current_file_index;
        uint8_t* components;
        size_t total_retrieved_size;
    };

} // namespace MDR

#endif
