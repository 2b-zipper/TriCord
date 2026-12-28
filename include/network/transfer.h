#ifndef NETWORK_TRANSFER_H
#define NETWORK_TRANSFER_H

#include "network/http_client.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

// File transfers that stream to or from the SD card instead of holding the whole body in memory:
// multipart uploads (message attachments) and downloads to a file (saving attachments, video playback).
namespace Network {

struct UploadFile {
	std::string path;        // sdmc:/... source file
	std::string name;        // file name sent to the server
	std::string contentType; // empty: guessed from the extension
};

// sent / total bytes; total is 0 while unknown.
using TransferProgress = std::function<void(uint64_t done, uint64_t total)>;

std::string guessContentType(const std::string &fileName);
std::string baseName(const std::string &path);
uint64_t fileSize(const std::string &path);

// POST multipart/form-data: a "payload_json" part followed by files[0..n]. Blocking, call from a worker thread.
HttpResponse uploadMultipart(const std::string &url, const std::map<std::string, std::string> &headers,
                             const std::string &payloadJson, const std::vector<UploadFile> &files,
                             const TransferProgress &progress, const std::atomic<bool> *cancel);

// GET url into path (written to path + ".part" then renamed). Blocking, call from a worker thread.
HttpResponse downloadToFile(const std::string &url, const std::string &path, const TransferProgress &progress,
                            const std::atomic<bool> *cancel);

// GET url from byte `offset` (an HTTP Range when > 0), handing the body to onData piece by piece. onStart runs
// before the first piece with the offset the body really starts at (0 if the server ignored Range) and the
// file's total size (0 if unknown); returning false from either stops the transfer. Blocking (worker thread).
using StreamStart = std::function<bool(uint64_t start, uint64_t total)>;
using StreamData = std::function<bool(const void *data, size_t length)>;
HttpResponse streamGet(const std::string &url, uint64_t offset, const StreamStart &onStart, const StreamData &onData,
                       const std::atomic<bool> *cancel);

// Runs transfer jobs one after the other on a background thread.
class TransferQueue {
  public:
	static TransferQueue &getInstance();
	void enqueue(std::function<void()> job);
	void shutdown();
	size_t pending() const { return queued.load(); }
	// Set by shutdown(): jobs pass it to their transfers so that quitting does not wait for them.
	static const std::atomic<bool> *cancelFlag();

  private:
	TransferQueue() = default;
	void ensureStarted();
	std::atomic<size_t> queued{0};
};

} // namespace Network

#endif // NETWORK_TRANSFER_H
