#include "recording_catalog_store.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

int main(int argc, char** argv)
{
    try
    {
        if (argc == 4 && (std::string(argv[2]) == "protect" || std::string(argv[2]) == "unprotect"))
        {
            rkrobot::detail::CatalogStore store(argv[1]);
            store.set_protected(argv[3], std::string(argv[2]) == "protect");
            return 0;
        }
        if (argc != 2)
        {
            std::cerr << "Usage: recording_catalog_probe PRIVATE_DIRECTORY [protect|unprotect ARTIFACT]\n"
                         "Opening a catalog resumes previously confirmed deletion intents.\n";
            return 2;
        }
        rkrobot::RecordingCatalog catalog(argv[1]);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        rkrobot::RecordingCatalogSnapshot state;
        do
        {
            state = catalog.snapshot();
            if (state.phase != "Starting")
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (std::chrono::steady_clock::now() < deadline);
        if (state.phase == "Starting")
        {
            throw std::runtime_error("Catalog inspection deadline exceeded");
        }
        // Phase is internal; artifact names are validated ASCII basenames.
        std::cout << "{\"phase\":\"" << state.phase << "\",\"ready\":" << state.ready
                  << ",\"missing\":" << state.missing << ",\"changed\":" << state.changed
                  << ",\"orphan\":" << state.orphan << ",\"partial\":" << state.partial
                  << ",\"unsafe\":" << state.unsafe
                  << ",\"pending_deletions\":" << state.pending_deletions
                  << ",\"recovered_deletions\":" << state.recovered_deletions
                  << ",\"scan_truncated\":" << (state.scan_truncated ? "true" : "false")
                  << ",\"latest_artifact\":\"" << state.latest_artifact << "\"}\n";
        if (state.phase == "Error")
        {
            std::cerr << state.error << '\n';
        }
        return state.phase == "Ready" ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
