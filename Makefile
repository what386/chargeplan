CC ?= cc
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
SYSCONFDIR ?= /etc
LOCALSTATEDIR ?= /var
SYSTEMD_SYSTEM_UNIT_DIR ?= $(shell $(PKG_CONFIG) --variable=systemdsystemunitdir systemd 2>/dev/null || printf '%s\n' '$(PREFIX)/lib/systemd/system')
CONFIG_DIR ?= $(SYSCONFDIR)/chargeplan
STATE_DIR ?= $(LOCALSTATEDIR)/lib/chargeplan

CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -g
CPPFLAGS ?=
LDFLAGS ?=
LDLIBS := $(shell $(PKG_CONFIG) --libs sqlite3 libudev)

SRC := src/cli.c src/config.c src/cron.c src/daemon.c src/main.c src/power.c src/predictor.c src/ready.c src/report.c src/store.c src/tick.c src/utils.c
OBJ := $(SRC:.c=.o)
DEP := $(SRC:.c=.d)
SCHEMA_SQL := src/schema.sql
SCHEMA_HEADER := build/schema_sql.h
UNIT_SRC := systemd/chargeplan.service
UNIT_BUILD := $(patsubst systemd/%,build/systemd/%,$(UNIT_SRC))
BIN := build/chargeplan
TEST_SRC := tests/test_support.c tests/test_config_power.c tests/test_predictor.c tests/test_store_report.c tests/test_main.c tests/test_ready.c
TEST_BIN := build/test_chargeplan
TEST_MAIN_OBJ := build/main_test.o

.PHONY: all build test clean install uninstall

all: build

build: $(BIN)

$(BIN): $(OBJ)
	mkdir -p build
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(SCHEMA_HEADER): $(SCHEMA_SQL)
	mkdir -p build
	awk '{ gsub(/\\/,"\\\\"); gsub(/"/,"\\\""); print "\"" $$0 "\\n\"" }' $< > $@

build/systemd/%: systemd/%
	mkdir -p build/systemd
	sed 's|@BINDIR@|$(BINDIR)|g' $< > $@

src/store.o: $(SCHEMA_HEADER)

%.o: %.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -Isrc -Ibuild -c -o $@ $<

$(TEST_MAIN_OBJ): src/main.c
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DCHARGEPLAN_TEST -MMD -MP -Isrc -Ibuild -c -o $@ $<

$(TEST_BIN): $(filter-out src/main.o,$(OBJ)) $(TEST_MAIN_OBJ) $(TEST_SRC)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -DCHARGEPLAN_TEST -o $@ $^ $(LDLIBS) -lm

test: $(TEST_BIN)
	$(TEST_BIN)

install: $(BIN) $(UNIT_BUILD)
	install -d "$(DESTDIR)$(BINDIR)" "$(DESTDIR)$(SYSTEMD_SYSTEM_UNIT_DIR)" "$(DESTDIR)$(CONFIG_DIR)" "$(DESTDIR)$(STATE_DIR)"
	install -m 0755 "$(BIN)" "$(DESTDIR)$(BINDIR)/chargeplan"
	install -m 0644 build/systemd/chargeplan.service "$(DESTDIR)$(SYSTEMD_SYSTEM_UNIT_DIR)/chargeplan.service"
	rm -f "$(DESTDIR)$(SYSTEMD_SYSTEM_UNIT_DIR)/chargeplan-fallback.service"
	rm -f "$(DESTDIR)$(SYSTEMD_SYSTEM_UNIT_DIR)/chargeplan-fallback.timer"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/chargeplan"
	rm -f "$(DESTDIR)$(SYSTEMD_SYSTEM_UNIT_DIR)/chargeplan.service"
	rm -f "$(DESTDIR)$(SYSTEMD_SYSTEM_UNIT_DIR)/chargeplan-fallback.service"
	rm -f "$(DESTDIR)$(SYSTEMD_SYSTEM_UNIT_DIR)/chargeplan-fallback.timer"

clean:
	rm -f $(OBJ) $(DEP)
	rm -rf build

-include $(DEP)
