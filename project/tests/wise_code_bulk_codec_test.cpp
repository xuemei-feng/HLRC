#include "wise_code/bulk_codec.h"
#include "wise_code/single_repair.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace W = ECProject::WiseCode;
namespace B = W::BulkCodec;
namespace S = W::SingleRepair;

int main() {
    constexpr std::size_t chunk_bytes = 32U * 19U;
    std::vector<std::vector<std::uint8_t>> chunks(W::Structure::kN,
                                                   std::vector<std::uint8_t>(chunk_bytes));
    for (std::size_t chunk = 0; chunk < chunks.size(); ++chunk) {
        for (std::size_t byte = 0; byte < chunk_bytes; ++byte) {
            chunks[chunk][byte] = static_cast<std::uint8_t>((chunk * 37U + byte * 13U) & 0xFFU);
        }
    }
    B::DataViews data{};
    B::ParityViews parity{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) {
        data[chunk] = {chunks[chunk].data(), chunk_bytes};
    }
    for (std::size_t chunk = 0; chunk < parity.size(); ++chunk) {
        parity[chunk] = {chunks[W::Structure::kK + chunk].data(), chunk_bytes};
    }
    B::Encoder encoder(WISE_CODE_ARTIFACT_PATH);
    encoder.encode(data, parity, 2U);

    S::Repairer repairer(WISE_CODE_ARTIFACT_PATH);
    const std::size_t subchunk_bytes = chunk_bytes / W::Structure::kAlpha;
    const std::size_t symbols = subchunk_bytes / W::GF16::kSerializedElementSize;
    for (const std::size_t lost : {0U, 4U, 96U, 99U}) {
        const auto recovered = repairer.recover_bulk_bytes_with_reader(
            lost, symbols,
            [&](std::size_t chunk, std::size_t subchunk) -> S::BulkByteView {
                return {chunks[chunk].data() + subchunk * subchunk_bytes, subchunk_bytes};
            }, {S::BulkRecoveryKernel::Simd, 2U});
        if (recovered != chunks[lost]) throw std::runtime_error("bulk round-trip mismatch");
    }
    std::cout << "WiseCode bulk codec round-trip test passed\n";
}
