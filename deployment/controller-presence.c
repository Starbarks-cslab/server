#include <string.h>
#include <cjson/cJSON.h>
#include <mosquitto/broker_plugin.h>

MOSQUITTO_PLUGIN_DECLARE_VERSION(5)

static cJSON *controllers;

static void report(void)
{
    char *json = cJSON_PrintUnformatted(controllers);
    if (!json || mosquitto_broker_publish_copy(NULL, "capsule-dispenser/v1/controllers/online",
                                               (int)strlen(json), json, 0, false, NULL) != MOSQ_ERR_SUCCESS) {
        mosquitto_log_printf(MOSQ_LOG_ERR, "Cannot publish controller presence");
    }
    cJSON_free(json);
}

static int presence(int event, void *data, void *userdata)
{
    (void)userdata;
    if (event == MOSQ_EVT_TICK) {
        ((struct mosquitto_evt_tick *)data)->next_s = 5;
        report();
        return MOSQ_ERR_SUCCESS;
    }

    struct mosquitto *client;
    if (event == MOSQ_EVT_CONNECT) {
        client = ((struct mosquitto_evt_connect *)data)->client;
    } else if (event == MOSQ_EVT_CLIENT_OFFLINE) {
        client = ((struct mosquitto_evt_client_offline *)data)->client;
    } else {
        client = ((struct mosquitto_evt_disconnect *)data)->client;
    }
    const char *role = mosquitto_client_username(client);
    const char *id = mosquitto_client_id(client);
    if (!id || !role || (strcmp(role, "main-controller") && strcmp(role, "module-controller"))) {
        return MOSQ_ERR_SUCCESS;
    }

    cJSON_DeleteItemFromObjectCaseSensitive(controllers, id);
    if (event == MOSQ_EVT_CONNECT && !cJSON_AddStringToObject(controllers, id, role)) {
        mosquitto_log_printf(MOSQ_LOG_ERR, "Cannot record controller connection");
    }
    report();
    return MOSQ_ERR_SUCCESS;
}

int mosquitto_plugin_init(mosquitto_plugin_id_t *identifier, void **userdata,
                          struct mosquitto_opt *options, int count)
{
    (void)userdata;
    (void)options;
    (void)count;
    controllers = cJSON_CreateObject();
    if (!controllers) return MOSQ_ERR_NOMEM;
    const int events[] = { MOSQ_EVT_CONNECT, MOSQ_EVT_DISCONNECT, MOSQ_EVT_CLIENT_OFFLINE, MOSQ_EVT_TICK };
    for (size_t i = 0; i < sizeof(events) / sizeof(events[0]); ++i) {
        int rc = mosquitto_callback_register(identifier, events[i], presence, NULL, NULL);
        if (rc != MOSQ_ERR_SUCCESS) return rc;
    }
    return MOSQ_ERR_SUCCESS;
}

int mosquitto_plugin_cleanup(void *userdata, struct mosquitto_opt *options, int count)
{
    (void)userdata;
    (void)options;
    (void)count;
    cJSON_Delete(controllers);
    return MOSQ_ERR_SUCCESS;
}
