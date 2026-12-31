// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio core's task (core/radio/radio_task.c) with the RTOS stubbed and a recorder in place of the state machine:
// how settings and requests from other tasks reach it, also when the request queue is full
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "../../core/radio/radio_task.c"

static int fails;
#define CHECK(c)	do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const hal_radio_t no_radio;
const board_t board = { .name = "test", .radio = &no_radio };
radio_roam_detail_t radio_roamd;
radio_t3_view_t radio_t3v;

// The clock and the scheduler: the radio task runs from run() until its wait would pass run_until
static uint32_t now, run_until;
static jmp_buf done;
static void (*task_fn)(void *);

uint32_t hal_millis(void) { return now; }
TickType_t xTaskGetTickCount(void) { return now; }
void vTaskSuspendAll(void) {}
BaseType_t xTaskResumeAll(void) { return pdTRUE; }
void rtos_task_create(TaskFunction_t task, const char *name, configSTACK_DEPTH_TYPE words, void *arg, UBaseType_t prio,
		      StackType_t *stack, StaticTask_t *tcb, TaskHandle_t *handle)
{
	task_fn = task;
}

static void run(uint32_t ms)
{
	run_until = now + ms;
	if (setjmp(done) == 0) {
		task_fn(NULL);
	}
}

// The locks: never taken twice, never given back unheld
static int held;
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf) { return &held; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
	CHECK(held == 0);
	held++;
	return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
	CHECK(held == 1);
	held--;
	return pdTRUE;
}

// The request queue. A sender that finds it full waits in vain: the radio task doesn't run meanwhile
static radio_req_t q[RADIO_QUEUE_LEN];
static unsigned q_len;
static uint32_t waited;
QueueHandle_t xQueueCreateStatic(UBaseType_t len, UBaseType_t size, uint8_t *items, StaticQueue_t *buf)
{
	CHECK(len == RADIO_QUEUE_LEN && size == sizeof(q[0]));
	return q;
}
BaseType_t xQueueSend(QueueHandle_t h, const void *item, TickType_t wait)
{
	if (q_len == RADIO_QUEUE_LEN) {
		now += wait;
		waited += wait;
		return 0;
	}
	q[q_len++] = *(const radio_req_t *)item;
	return pdTRUE;
}
BaseType_t xQueueReceive(QueueHandle_t h, void *item, TickType_t wait)
{
	if (q_len > 0) {
		*(radio_req_t *)item = q[0];
		memmove(&q[0], &q[1], --q_len * sizeof(q[0]));
		return pdTRUE;
	}
	if (wait > 0 && (int32_t)(now + wait - run_until) > 0) {
		longjmp(done, 1);
	}
	now += wait;
	return 0;
}
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t h) { return RADIO_QUEUE_LEN - q_len; }

// The state machine: what reached it, in order ('S' settings, 'P' a power request). It holds one
// field (backlight_dim_s) to 100 at most, so the settings in force can be told from the ones sent
static char order[64];
static int32_t privacy_arg;	// the last RREQ_DMR_PRIVACY's
static unsigned applied;
static uint16_t applied_dim;
static void note(char c)
{
	size_t n = strlen(order);
	if (n + 1 < sizeof(order)) {
		order[n] = c;
		order[n + 1] = 0;
	}
}
void radio_settings_default(radio_settings_t *s) { memset(s, 0, sizeof(*s)); }
void radio_sm_init(radio_sm_t *m, uint32_t now_ms) { memset(m, 0, sizeof(*m)); }
void radio_sm_request(radio_sm_t *m, const radio_req_t *req, uint32_t now_ms)
{
	if (req->type == RREQ_POWER) {
		note('P');
	} else if (req->type == RREQ_PTT) {
		note('T');
	}
#if CONFIG_DMR_PRIVACY
	else if (req->type == RREQ_DMR_PRIVACY) {
		privacy_arg = req->arg;
		note('K');
	}
#endif
}
void radio_sm_set_settings(radio_sm_t *m, const radio_settings_t *s, uint32_t now_ms)
{
	applied++;
	applied_dim = s->backlight_dim_s;
	m->set = *s;
	if (m->set.backlight_dim_s > 100) {
		m->set.backlight_dim_s = 100;
	}
	note('S');
}
void radio_sm_poll(radio_sm_t *m, uint32_t now_ms) {}
// The modes' settings as each engine took them in ('p' P25, 'n' NXDN, 'y' YSF, 'm' M17)
#if CONFIG_P25
static radio_p25_settings_t got_p25;
void radio_p25_set_settings(const radio_p25_settings_t *s) { got_p25 = *s; note('p'); }
#endif
#if CONFIG_NXDN
static radio_nxdn_settings_t got_nxdn;
void radio_nxdn_set_settings(const radio_nxdn_settings_t *s) { got_nxdn = *s; note('n'); }
#endif
#if CONFIG_YSF
static radio_ysf_settings_t got_ysf;
void radio_ysf_set_settings(const radio_ysf_settings_t *s) { got_ysf = *s; note('y'); }
bool radio_ysf_wx_arm(uint8_t cmd, uint32_t arg, const char *text) { return false; }
#endif
#if CONFIG_M17
static radio_m17_settings_t got_m17;
void radio_m17_set_settings(const radio_m17_settings_t *s) { got_m17 = *s; note('m'); }
#endif
void radio_sm_tick(radio_sm_t *m, uint32_t now_ms) {}
void radio_sm_shown_view(const radio_sm_t *m, radio_view_t *v) { *v = m->view; }
bool radio_sm_t3_brief(radio_sm_t *m) { return false; }
void radio_t3_dial_args(const char *digits, uint32_t w[2]) { w[0] = w[1] = 0; }
radio_vfo_copy_t radio_vfo_copy_check(const channel_t *ch, bool in_vfo) { return (radio_vfo_copy_t)0; }
uint8_t batt_backlight_pct(uint8_t brightness, uint16_t dim_s, uint16_t off_s, uint32_t idle_ms, uint8_t level) { return 0; }
void beep_tone_run(uint32_t now_ms) {}
int32_t beep_tone_wait(uint32_t now_ms) { return -1; }
void dmr_call_set_wake(void (*fn)(void)) {}
void dmr_call_set_wake_listen(void (*fn)(bool listen)) {}
void dmrDataServiceSetLock(void (*lock)(void), void (*unlock)(void)) {}
void dmr_emergency_set_lock(void (*lock)(void), void (*unlock)(void)) {}
void position_set_lock(void (*lock)(void), void (*unlock)(void)) {}
void zone_edit_settle(void) {}

static void start(void)
{
	order[0] = 0;
	applied = 0;
	waited = 0;
}

static void send_dim(uint16_t dim_s)
{
	radio_settings_t s;
	radio_get_settings(&s);
	s.backlight_dim_s = dim_s;
	radio_set_settings(&s);
}

static uint16_t dim(void)
{
	radio_settings_t s;
	radio_get_settings(&s);
	return s.backlight_dim_s;
}

static void fill(void)
{
	while (q_len < RADIO_QUEUE_LEN) {
		radio_req_power(1);
	}
}

static uint32_t dropped(void)
{
	uint32_t h, d;
	radio_req_stats(&h, &d);
	return d;
}

int main(void)
{
	radio_core_start();
	CHECK(task_fn != NULL);

	// With room in the queue: applied once, in its place among the requests; read back as sent, then as in force
	start();
	radio_req_power(1);
	send_dim(200);
	radio_req_power(1);
	CHECK(dim() == 200);
	run(RADIO_POLL_MS);
	CHECK(applied == 1 && strcmp(order, "PSP") == 0);
	CHECK(dim() == 100);

	// A full queue doesn't lose them: applied within one poll period, and what a read returns is what is in force
	start();
	while (q_len < RADIO_QUEUE_LEN) {
		radio_req_power(1);
	}
	uint32_t lost = dropped();
	send_dim(300);
	CHECK(dim() == 300);
	run(RADIO_POLL_MS);
	CHECK(applied == 1 && applied_dim == 300);
	CHECK(dim() == 100);
	CHECK(waited == pdMS_TO_TICKS(50) && dropped() == lost);	// nothing was lost, so nothing is counted

	// A change that found no room, then a PTT once there is: the change is in force first (transmit inhibit)
	start();
	while (q_len < RADIO_QUEUE_LEN) {
		radio_req_power(1);
	}
	send_dim(50);
	q_len--;			// the radio task took one in
	radio_req_ptt(true);
	run(RADIO_POLL_MS);
	CHECK(applied == 1 && applied_dim == 50 && strchr(order, 'S') != NULL && strchr(order, 'S') < strchr(order, 'T'));

	// Two changes behind a full queue: both callers' fields, applied together
	start();
	while (q_len < RADIO_QUEUE_LEN) {
		radio_req_power(1);
	}
	send_dim(40);
	radio_settings_t s;
	radio_get_settings(&s);
	s.backlight_off_s = 70;
	radio_set_settings(&s);
	run(RADIO_POLL_MS);
	radio_get_settings(&s);
	CHECK(applied == 1 && s.backlight_dim_s == 40 && s.backlight_off_s == 70);

#if CONFIG_P25 && CONFIG_NXDN && CONFIG_YSF
	// Each mode's settings behind a full queue: the latest taken in before the next request, which may be a PTT
	start();
	fill();
	radio_p25_settings_t p25;
	radio_nxdn_settings_t nxdn;
	radio_ysf_settings_t ysf;
	memset(&p25, 0x11, sizeof p25);
	memset(&nxdn, 0x22, sizeof nxdn);
	memset(&ysf, 0x33, sizeof ysf);
	radio_req_p25_settings(&p25);
	radio_req_nxdn_settings(&nxdn);
	radio_req_ysf_settings(&ysf);
	q_len--;
	radio_req_ptt(true);
	run(RADIO_POLL_MS);
	CHECK(memcmp(&got_p25, &p25, sizeof p25) == 0);
	CHECK(memcmp(&got_nxdn, &nxdn, sizeof nxdn) == 0);
	CHECK(memcmp(&got_ysf, &ysf, sizeof ysf) == 0);
	const char *ptt = strchr(order, 'T');
	CHECK(ptt && strchr(order, 'p') && strchr(order, 'n') && strchr(order, 'y') && strchr(order, 'p') < ptt &&
	      strchr(order, 'n') < ptt && strchr(order, 'y') < ptt);
#endif
#if CONFIG_M17
	// M17's, the last of the pending bits: the same behind a full queue, and once in its place with room
	radio_m17_settings_t m17 = { .can = 5, .can_squelch = true, .dst = 0x123456789ABCu, .callsign = "AB1CD" };
	start();
	fill();
	radio_req_m17_settings(&m17);
	q_len--;
	radio_req_ptt(true);
	run(RADIO_POLL_MS);
	CHECK(got_m17.can == 5 && got_m17.can_squelch && got_m17.dst == m17.dst && strcmp(got_m17.callsign, "AB1CD") == 0);
	const char *key = strchr(order, 'T');
	CHECK(key && strchr(order, 'm') && strchr(order, 'm') < key);
	start();
	m17.can = 6;
	radio_req_power(1);
	radio_req_m17_settings(&m17);
	radio_req_power(1);
	run(RADIO_POLL_MS);
	CHECK(strcmp(order, "PmP") == 0 && got_m17.can == 6);
#endif
#if CONFIG_DMR_PRIVACY
	// A key change behind a full queue, with an older one still queued: the radio ends on the newer key
	start();
	q_len = 0;
	radio_req_dmr_privacy(1, 0x1111);
	fill();
	radio_req_dmr_privacy(2, 0x2222);
	run(RADIO_POLL_MS);
	CHECK(privacy_arg == (int32_t)((2u << 16) | 0x2222));
#endif

	// Nothing new: nothing applied again
	start();
	run(10 * RADIO_POLL_MS);
	CHECK(applied == 0);

	printf("radioTaskTest: %s\n", fails == 0 ? "passed" : "FAILED");
	return fails != 0;
}
