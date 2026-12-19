#include "esp_commands.hpp"

#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jamzero/node/node_controller.hpp"

namespace jamzero::esp {

namespace {

// A command or other work handed over, on the caller's stack: the control task does it and gives the semaphore
struct Job {
    const domain::Command* command = nullptr;
    const std::function<void()>* work = nullptr;
    domain::CommandStatus status = domain::CommandStatus::Failed;
    SemaphoreHandle_t done = nullptr;
};

node::NodeController* controller = nullptr;
TaskHandle_t runner = nullptr;
QueueHandle_t queue = nullptr;

void run(Job& job) {
    if (job.work) (*job.work)();
    else job.status = controller->submit(*job.command);
}

// Hands a job to the control task and waits for it
void runThere(Job& job) {
    StaticSemaphore_t storage;
    job.done = xSemaphoreCreateBinaryStatic(&storage);
    Job* p = &job;
    xQueueSend(queue, &p, portMAX_DELAY);
    xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
}

}  // namespace

void startCommandTask(node::NodeController& c) {
    controller = &c;
    runner = xTaskGetCurrentTaskHandle();
    queue = xQueueCreate(8, sizeof(Job*));
}

void serviceCommands(TickType_t wait) {
    const TickType_t start = xTaskGetTickCount();
    for (;;) {
        const TickType_t spent = xTaskGetTickCount() - start;
        if (spent >= wait) return;
        Job* job = nullptr;
        if (xQueueReceive(queue, &job, wait - spent) != pdTRUE) return;
        run(*job);
        xSemaphoreGive(job->done);
    }
}

domain::CommandStatus runCommand(const domain::Command& command) {
    if (!controller) return domain::CommandStatus::Unsupported;
    if (xTaskGetCurrentTaskHandle() == runner) return controller->submit(command);
    Job job;
    job.command = &command;
    runThere(job);
    return job.status;
}

bool runOnCommandTask(const std::function<void()>& work) {
    if (!controller) return false;
    if (xTaskGetCurrentTaskHandle() == runner) {
        work();
        return true;
    }
    Job job;
    job.work = &work;
    runThere(job);
    return true;
}

}  // namespace jamzero::esp
