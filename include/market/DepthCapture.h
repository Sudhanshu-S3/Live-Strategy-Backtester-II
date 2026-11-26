#ifndef HFT_SYSTEM_DEPTHCAPTURE_H
#define HFT_SYSTEM_DEPTHCAPTURE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hft_system
{
    enum class SnapshotPurpose
    {
        Sync,       // used to (re)build the live book
        Checkpoint  // only compared against the live book
    };

    // Capture file format (JSON lines), written by WebSocketDataHandler in the order it processed
    // things:
    //  - every WebSocket text frame, verbatim, one per line;
    //  - every REST snapshot it used, wrapped as
    //    {"snapshot":"BTCUSDT","purpose":"sync"|"checkpoint","depth":20,"recv_ms":...,"data":<REST
    //    body>}
    // Replaying the lines in order through DepthSync rebuilds exactly the books of the live run.
    std::string make_snapshot_line(const std::string& symbol,
                                   SnapshotPurpose    purpose,
                                   size_t             depth,
                                   int64_t            recv_ms,
                                   const std::string& body);

    struct CaptureRecord
    {
        bool            is_snapshot = false;
        std::string     text;  // a frame: the raw frame; a snapshot: the REST body
        std::string     symbol;
        SnapshotPurpose purpose = SnapshotPurpose::Sync;
        size_t          depth   = 0;
    };

    // Loads every non-empty line. Throws std::runtime_error if the file cannot be read or a
    // snapshot line is malformed.
    std::vector<CaptureRecord> load_capture(const std::string& path);

}  // namespace hft_system
#endif  // HFT_SYSTEM_DEPTHCAPTURE_H
