#pragma once
#include <memory>
class JobStore;

// Called after the one process-wide HCNetSDK and existing controllers start.
void startManagement(std::shared_ptr<JobStore> store);
void stopManagement();
