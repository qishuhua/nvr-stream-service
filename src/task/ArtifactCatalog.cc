#include "task/ArtifactCatalog.h"

#include "common/TimeUtils.h"
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <json/json.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <limits>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace fs=std::filesystem;
namespace {
struct Fd {
  int value;
  ~Fd() { if (value >= 0) ::close(value); }
};
std::string serialize(const Json::Value &j) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  return Json::writeString(builder, j);
}
Json::Value parse(const std::string &s) {
  Json::CharReaderBuilder builder;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value j;
  if (!reader->parse(s.data(), s.data()+s.size(), &j, nullptr) || !j.isObject())
    throw std::runtime_error("录像产物记录格式无效");
  return j;
}
std::string artifactPayload(const ArtifactCatalog::Entry &e, bool deleted,
                            const std::string &taskPayload) {
  Json::Value j;
  j["task"] = taskPayload;
  j["fingerprint"] = e.fingerprint;
  j["expiresMs"] = Json::Int64(e.expiresMs);
  j["deleted"] = deleted;
  return serialize(j);
}

using Key = std::array<unsigned char,32>;
Key createKey(const std::shared_ptr<JobStore> &store) {
  Key key{};
  if (!store) {
    if (RAND_bytes(key.data(), key.size()) != 1) throw std::runtime_error("无法生成录像复用密钥");
    return key;
  }
  const auto path = store->directory() / "artifact-key";
  Fd existing{::open(path.c_str(), O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)};
  if (existing.value >= 0) {
    struct stat st{};
    if (::fstat(existing.value, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size != static_cast<off_t>(key.size()) || (st.st_mode & 077) ||
        ::read(existing.value, key.data(), key.size()) != static_cast<ssize_t>(key.size()))
      throw std::runtime_error("录像复用密钥文件不正确");
    return key;
  }
  if (errno != ENOENT || RAND_bytes(key.data(), key.size()) != 1)
    throw std::runtime_error("无法打开或生成录像复用密钥");
  // JobStore holds an exclusive directory lock. Rename publishes a complete key.
  const auto part = store->directory() / ".artifact-key.tmp";
  Fd tmp{::open(part.c_str(), O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK, 0600)};
  if (tmp.value < 0 || ::fchmod(tmp.value, 0600) != 0 ||
      ::write(tmp.value,key.data(),key.size()) != static_cast<ssize_t>(key.size()) ||
      ::fsync(tmp.value) != 0 || ::rename(part.c_str(),path.c_str()) != 0)
    throw std::runtime_error("无法保存录像复用密钥");
  return key;
}
bool sameRegularSize(const fs::path &path, uint64_t expected) {
  struct stat st{};
  return expected && ::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
         st.st_size > 0 && static_cast<uint64_t>(st.st_size) == expected;
}
}

ArtifactCatalog::ArtifactCatalog(std::shared_ptr<JobStore> db, fs::path outputDir,
                                 int64_t ttlSeconds, size_t maxEntries)
    : store_(std::move(db)), output_(std::move(outputDir)), ttlMs_(ttlSeconds*1000),
      maxEntries_(maxEntries), key_(createKey(store_)) {
  if (!store_) return;
  std::vector<JobStore::Change> expiryUpdates;
  for (const auto &[id, payload] : store_->read("artifact")) {
    const auto j = parse(payload);
    auto e = std::make_shared<Entry>();
    e->task = nvr_state::decodeTask(id, j["task"].asString());
    if (e->task->artifactId != id || e->task->status.load() != TaskStatus::kCompleted)
      throw std::runtime_error("录像产物状态无效");
    e->fingerprint = j["fingerprint"].asString();
    // Apply the file retention policy from completion even for files indexed before restart.
    e->expiresMs = e->task->finishedMs + ttlMs_;
    e->deleted = j["deleted"].asBool();
    if(!e->deleted && e->expiresMs!=j["expiresMs"].asInt64())
      expiryUpdates.push_back({"artifact",id,artifactPayload(*e,false,j["task"].asString())});
    entries_.emplace(id, std::move(e));
  }
  store_->apply(expiryUpdates);
  sweep();
}

std::string ArtifactCatalog::fingerprint(const DownloadTask &t) const {
  // Verify matching credentials without retaining the submitted username/password in task rows.
  std::string data;
  for (const auto &part : {t.ip,std::to_string(t.port),std::to_string(t.channel),
                           timeutil::compactDvrTime(t.dvrStart),timeutil::compactDvrTime(t.dvrStop),
                           t.mode,std::to_string(t.streamType),t.username,t.password}) {
    data += std::to_string(part.size()) + ":" + part;
  }
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned n=0;
  if (!HMAC(EVP_sha256(),key_.data(),static_cast<int>(key_.size()),
            reinterpret_cast<const unsigned char*>(data.data()),data.size(),digest,&n))
    throw std::runtime_error("无法生成录像复用标识");
  std::string hex;
  constexpr char digits[]="0123456789abcdef";
  for (unsigned i=0;i<n;++i) {
    hex += digits[digest[i]>>4];
    hex += digits[digest[i]&15];
  }
  return hex;
}

void ArtifactCatalog::save(const DownloadTask &task, std::string payload) {
  auto e=std::make_shared<Entry>();
  e->task=nvr_state::decodeTask(task.taskId,payload);
  e->fingerprint=task.artifactFingerprint;
  e->expiresMs=e->task->finishedMs+ttlMs_;
  if (!sameRegularSize(output_/task.fileName, task.downloadedBytes.load()))
    throw std::runtime_error("录像产物缺失或文件大小不符");
  std::lock_guard<std::mutex> lock(mutex_);
  const auto inserted=entries_.emplace(task.artifactId,e);
  if (!inserted.second) throw std::runtime_error("录像产物 ID 重复");
  try {
    if (store_) store_->apply({{"artifact",task.artifactId,artifactPayload(*e,false,payload)},
                               {"download",task.taskId,std::move(payload)}});
  } catch (...) {
    entries_.erase(inserted.first);
    throw;
  }
}

bool ArtifactCatalog::available(const Entry &e, int64_t now) const {
  return !e.deleted && e.expiresMs>now &&
      sameRegularSize(output_/e.task->fileName,e.task->downloadedBytes.load());
}

std::shared_ptr<DownloadTask> ArtifactCatalog::reuse(const std::string &fingerprint) {
  if (fingerprint.empty()) return {};
  std::lock_guard<std::mutex> lock(mutex_);
  const auto now=timeutil::nowMs();
  std::shared_ptr<DownloadTask> best;
  for (const auto &[id,e]:entries_)
    if (e->fingerprint==fingerprint && available(*e,now) &&
        (!best || e->task->finishedMs>best->finishedMs))
      best=e->task;
  return best;
}

std::shared_ptr<DownloadTask> ArtifactCatalog::taskFor(const std::string &id,int64_t *expiresMs) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it=entries_.find(id);
  if (it==entries_.end() || !available(*it->second,timeutil::nowMs())) return {};
  if (expiresMs) *expiresMs=it->second->expiresMs;
  return it->second->task;
}

std::vector<std::shared_ptr<const ArtifactCatalog::Entry>> ArtifactCatalog::list(size_t limit,size_t offset) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<std::shared_ptr<const Entry>> out;
  const auto now=timeutil::nowMs();
  for (const auto &[id,e]:entries_) if(available(*e,now)) out.push_back(e);
  std::sort(out.begin(),out.end(),[](const auto &a,const auto &b){
    if(a->task->finishedMs!=b->task->finishedMs) return a->task->finishedMs>b->task->finishedMs;
    return a->task->artifactId<b->task->artifactId;
  });
  if(offset>=out.size())return {};
  if(offset)out.erase(out.begin(),out.begin()+offset);
  if(out.size()>limit)out.resize(limit);
  return out;  // Immutable task snapshot and expiry; mutable reader/deletion fields are not exposed by the API.
}

std::vector<std::shared_ptr<const ArtifactCatalog::Entry>> ArtifactCatalog::matching(const DownloadTask &connection) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto now=timeutil::nowMs();
  std::vector<std::shared_ptr<const Entry>> matches;
  DownloadTask identity;
  identity.ip=connection.ip; identity.port=connection.port;
  identity.channel=connection.channel; identity.username=connection.username; identity.password=connection.password;
  for(const auto &[id,entry]:entries_) {
    const auto &file=*entry->task;
    if(entry->fingerprint.empty()||file.ip!=identity.ip||file.port!=identity.port||file.channel!=identity.channel||
       !available(*entry,now)) continue;
    identity.mode=file.mode;identity.streamType=file.streamType;
    if(!timeutil::parseDvrTime(file.startTime,identity.dvrStart)||
       !timeutil::parseDvrTime(file.endTime,identity.dvrStop))continue;
    if(fingerprint(identity)==entry->fingerprint) matches.push_back(entry);
  }
  return matches;
}

ArtifactCatalog::Lease::Lease(std::shared_ptr<Entry> entry,int fd,uint64_t size)
    : entry_(std::move(entry)),fd_(fd),remaining_(size) { ++entry_->readers; }
ArtifactCatalog::Lease::~Lease() {
  ::close(fd_);
  --entry_->readers;
}
size_t ArtifactCatalog::Lease::read(char *buffer,size_t size) {
  if (!remaining_ || !size) return 0;
  const auto count=static_cast<size_t>(std::min<uint64_t>(size,remaining_));
  ssize_t n;
  do { n=::read(fd_,buffer,count); } while (n<0 && errno==EINTR);
  if (n<=0) return 0;
  remaining_-=static_cast<uint64_t>(n);
  return static_cast<size_t>(n);
}
std::shared_ptr<ArtifactCatalog::Lease> ArtifactCatalog::acquire(const std::string &id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it=entries_.find(id);
  if (it==entries_.end() || it->second->deleted || it->second->expiresMs<=timeutil::nowMs()) return {};
  auto e=it->second;
  Fd file{::open((output_/e->task->fileName).c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)};
  struct stat st{};
  if (file.value<0 || ::fstat(file.value,&st)!=0 || !S_ISREG(st.st_mode) || st.st_size<=0 ||
      static_cast<uint64_t>(st.st_size)!=e->task->downloadedBytes.load())
    return {};
  auto *lease=new Lease(std::move(e),file.value,static_cast<uint64_t>(st.st_size));
  file.value=-1;
  return std::shared_ptr<Lease>(lease);
}

void ArtifactCatalog::retire(Entry &e) {
  if(e.deleted) return;
  if(store_) store_->apply({{"artifact",e.task->artifactId,artifactPayload(
      e,true,nvr_state::encodeTask(*e.task,TaskStatus::kCompleted))}});
  e.deleted=true;
}
void ArtifactCatalog::purgeDeleted() {
  for(auto it=entries_.begin();it!=entries_.end();) {
    const auto &e=*it->second;
    if (!e.deleted || e.readers.load()!=0) { ++it; continue; }
    std::error_code ec;
    fs::remove(output_/e.task->fileName,ec);
    if(ec) { ++it; continue; }  // Keep the tombstone and retry.
    if(store_) store_->apply({{"artifact",it->first,std::nullopt}});
    it=entries_.erase(it);
  }
}
bool ArtifactCatalog::remove(const std::string &id) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it=entries_.find(id);
  if (it==entries_.end()) return false;
  retire(*it->second);
  // Logical deletion is already durable; the periodic sweep retries physical cleanup.
  try { purgeDeleted(); } catch (const std::exception &) {}
  return true;
}
void ArtifactCatalog::sweep() {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto now=timeutil::nowMs();
  std::vector<std::shared_ptr<Entry>> retained;
  for(const auto &[id,e]:entries_) {
    if(e->deleted) continue;
    if(e->expiresMs<=now) retire(*e);
    else retained.push_back(e);
  }
  if(retained.size()>maxEntries_) {
    std::sort(retained.begin(),retained.end(),[](const auto &a,const auto &b){
      return a->task->finishedMs<b->task->finishedMs;
    });
    for(size_t i=0;i<retained.size()-maxEntries_;++i)retire(*retained[i]);
  }
  purgeDeleted();
}
void ArtifactCatalog::protect(std::set<std::string> &names) {
  std::lock_guard<std::mutex> lock(mutex_);
  for(const auto &[id,e]:entries_) names.insert(e->task->fileName);
}
