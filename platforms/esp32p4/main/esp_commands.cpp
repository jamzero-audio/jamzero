#include "esp_commands.hpp"

#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jamzero/node/node_controller.hpp"

namespace jamzero::esp {

namespace {

// A command handed over, on the caller's stack: the control task fills the status and gives the semaphore
struct Job {
    const domain::Command* command = nullptr;
    domain::CommandStatus status = domain::CommandStatus::Failed;
    SemaphoreHandle_t done = nullptr;
};

node::NodeController* controller = nullptr;
TaskHandle_t runner = nullptr;
QueueHandle_t queue = nullptr;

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
        job->status = controller->submit(*job->command);
        xSemaphoreGive(job->done);
    }
}

domain::CommandStatus runCommand(const domain::Command& command) {
    if (!controller) return domain::CommandStatus::Unsupported;
    if (xTaskGetCurrentTaskHandle() == runner) return controller->submit(command);
    StaticSemaphore_t storage;
    Job job;
    job.command = &command;
    job.done = xSemaphoreCreateBinaryStatic(&storage);
    Job* p = &job;
    xQueueSend(queue, &p, portMAX_DELAY);
    xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    return job.status;
}

}  // namespace jamzero::esp
