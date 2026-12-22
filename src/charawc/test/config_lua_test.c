#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <lualib.h>
#include "chara.h"
#include "bar_schema.h"
#include "config_lua.h"

_Static_assert(BAR_WORKSPACES_COUNT_MAX == CHARA_WORKSPACES,
               "bar workspace limit must match CHARA_WORKSPACES");
_Static_assert(BAR_TIMED_INTERVAL_MIN >= 1, "timed bar modules must not allow 0");
_Static_assert(BAR_VOLUME_INTERVAL_MIN == 0, "volume module supports SIGUSR1-only mode");

static void run(const char *source, bool cancelled)
{
	struct config_lua_budget budget = {0};
	clock_gettime(CLOCK_MONOTONIC, &budget.start);
	lua_State *L = lua_newstate(config_lua_alloc, &budget);
	assert(L);
	luaL_requiref(L, "_G", luaopen_base, 1);
	lua_pop(L, 1);
	config_lua_protect_calls(L);
	lua_sethook(L, config_lua_hook, LUA_MASKCOUNT, 1000);
	/* A broken cancellation implementation must not hang the test suite. */
	alarm(2);
	int status = luaL_loadbufferx(L, source, strlen(source), "budget test", "t");
	if (status == LUA_OK) status = lua_pcall(L, 0, 0, 0);
	alarm(0);
	if (cancelled) {
		assert(status != LUA_OK && budget.exhausted);
		assert(lua_type(L, -1) == LUA_TSTRING);
		assert(strstr(lua_tostring(L, -1), "execution limit"));
	} else {
		if (status != LUA_OK) {
			fprintf(stderr, "%s\n",
			        lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "(non-string error)");
		}
		assert(status == LUA_OK && !budget.exhausted);
	}
	lua_close(L);
	assert(budget.bytes == 0);
}

static void test_alloc_budget(void)
{
	const size_t limit = 64u * 1024u * 1024u;
	struct config_lua_budget budget = {0};

	assert(config_lua_alloc(&budget, NULL, 0, limit + 1) == NULL);
	assert(budget.bytes == 0);

	void *p = config_lua_alloc(&budget, NULL, 0, 16u * 1024u * 1024u);
	assert(p && budget.bytes == 16u * 1024u * 1024u);

	void *p2 = config_lua_alloc(&budget, p, 16u * 1024u * 1024u, 32u * 1024u * 1024u);
	assert(p2 && budget.bytes == 32u * 1024u * 1024u);

	assert(config_lua_alloc(&budget, p2, 32u * 1024u * 1024u, limit + 1) == NULL);
	assert(budget.bytes == 32u * 1024u * 1024u);

	assert(config_lua_alloc(&budget, p2, 32u * 1024u * 1024u, 0) == NULL);
	assert(budget.bytes == 0);

	/* Exercise the Lua VM hitting the 64 MiB ceiling (no instruction hook). */
	memset(&budget, 0, sizeof(budget));
	lua_State *L = lua_newstate(config_lua_alloc, &budget);
	assert(L);
	luaL_requiref(L, "_G", luaopen_base, 1);
	lua_pop(L, 1);
	const char *oom_src = "local t={} for i=1,2000000 do t[i]={1,2,3,4,5,6,7,8,9,10} end";
	alarm(5);
	int status = luaL_loadbufferx(L, oom_src, strlen(oom_src), "oom test", "t");
	if (status == LUA_OK) status = lua_pcall(L, 0, 0, 0);
	alarm(0);
	assert(status == LUA_ERRMEM);
	assert(budget.bytes <= limit);
	lua_close(L);
	assert(budget.bytes == 0);

	/* Repeated alloc/drop cycles must not leak byte accounting. */
	memset(&budget, 0, sizeof(budget));
	L = lua_newstate(config_lua_alloc, &budget);
	assert(L);
	luaL_requiref(L, "_G", luaopen_base, 1);
	lua_pop(L, 1);
	const char *churn_src =
	    "for r=1,20 do local t={} for i=1,5000 do t[i]={1,2,3,4} end end";
	alarm(5);
	status = luaL_loadbufferx(L, churn_src, strlen(churn_src), "churn test", "t");
	if (status == LUA_OK) status = lua_pcall(L, 0, 0, 0);
	alarm(0);
	assert(status == LUA_OK);
	lua_gc(L, LUA_GCCOLLECT, 0);
	assert(budget.bytes < 2u * 1024u * 1024u);
	lua_close(L);
	assert(budget.bytes == 0);
}

static void test_wall_clock_budget(void)
{
	struct config_lua_budget budget = {0};
	clock_gettime(CLOCK_MONOTONIC, &budget.start);
	budget.start.tv_sec -= 1; /* already well past the 250 ms budget */
	lua_State *L = lua_newstate(config_lua_alloc, &budget);
	assert(L);
	luaL_requiref(L, "_G", luaopen_base, 1);
	lua_pop(L, 1);
	config_lua_protect_calls(L);
	lua_sethook(L, config_lua_hook, LUA_MASKCOUNT, 1000);
	const char *src = "local s=0 for i=1,2000 do s=s+i end return s";
	alarm(2);
	int status = luaL_loadbufferx(L, src, strlen(src), "clock test", "t");
	if (status == LUA_OK) status = lua_pcall(L, 0, 0, 0);
	alarm(0);
	assert(status != LUA_OK && budget.exhausted);
	assert(budget.instructions < 1000000);
	assert(lua_type(L, -1) == LUA_TSTRING);
	assert(strstr(lua_tostring(L, -1), "execution limit"));
	lua_close(L);
	assert(budget.bytes == 0);
}

static void test_bar_schema(void)
{
	assert(BAR_OPTION_COUNT(bar_module_names) == 8);
	assert(BAR_OPTION_COUNT(bar_taskbar_scopes) == 3);
	assert(BAR_OPTION_COUNT(bar_taskbar_overflows) == 3);
	for (size_t i = 0; i < BAR_OPTION_COUNT(bar_module_names); ++i)
		assert(bar_module_names[i] && bar_module_names[i][0]);
	for (size_t i = 0; i < BAR_OPTION_COUNT(bar_taskbar_scopes); ++i)
		assert(bar_taskbar_scopes[i] && bar_taskbar_scopes[i][0]);
	for (size_t i = 0; i < BAR_OPTION_COUNT(bar_taskbar_overflows); ++i)
		assert(bar_taskbar_overflows[i] && bar_taskbar_overflows[i][0]);
}

int main(void)
{
	run("local ok,a,b,c = pcall(function(x) return x,nil,3 end,2); "
	    "assert(ok and a==2 and b==nil and c==3); "
	    "local marker={}; local ok,e=pcall(function() error(marker) end); "
	    "assert(not ok and e==marker); "
	    "local ok,a,b=xpcall(function(x) return x,4 end,function(e) return e end,3); "
	    "assert(ok and a==3 and b==4); "
	    "local ok,e=xpcall(function() error(marker) end,function(e) "
	    "assert(e==marker); return 7 end); assert(not ok and e==7); "
	    "local ok,e=xpcall(function() error(marker) end,function() error('handler') end); "
	    "assert(not ok and e~=nil)", false);
	run("while true do end", true);
	run("while true do pcall(function() while true do end end) end", true);
	run("pcall(function() while true do pcall(function() while true do end end) end end)", true);
	run("xpcall(function() while true do end end,function() while true do end end)", true);
	run("pcall(function() xpcall(function() while true do end end, "
	    "function() return 'caught' end) end)", true);
	run("xpcall(function() error('ordinary') end,function() "
	    "while true do pcall(function() while true do end end) end end)", true);
	test_alloc_budget();
	test_wall_clock_budget();
	test_bar_schema();
	puts("Lua config: protected-call semantics, budgets, and bar schema passed");
	return 0;
}
