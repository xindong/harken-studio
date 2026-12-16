#include "harken/dsp/InterpKernels.h"
#include <cstdio>


template<int Taps>
void WriteTable(double beta) {
    harken::KaiserSincTable<Taps> table;
    table.Init(beta);
    std::printf("const KaiserSincTable<%d> ResampleTables::sinc%d = {{\n", Taps, Taps);
    for (const auto& row : table.coeff) {
        std::printf("    {");
        for (int tap = 0; tap < Taps; ++tap)
            std::printf("%s%.6af", tap ? ", " : "", static_cast<double>(row[tap]));
        std::printf("},\n");
    }
    std::printf("}};\n\n");
}

int main() {
    std::printf("// Generated from KaiserSincTable::Init by GenerateLegacySincTables.cpp.\n");
    WriteTable<8>(5.0);
    WriteTable<16>(9.0);
}
