PREFIX ?= /usr/local
DESTDIR ?=
UPDATE_DESKTOP_CACHES ?= yes
share = $(DESTDIR)$(PREFIX)/share
icons := $(wildcard hicolor/*/mimetypes/text-x-wind.png)

.PHONY: install uninstall refresh

install:
	install -Dm644 wind-lang.xml "$(share)/mime/packages/wind-lang.xml"
	@set -e; for icon in $(icons); do \
		install -Dm644 "$$icon" "$(share)/icons/$$icon"; \
	done
	@$(MAKE) --no-print-directory refresh

uninstall:
	rm -f "$(share)/mime/packages/wind-lang.xml"
	@set -e; for icon in $(icons); do \
		rm -f "$(share)/icons/$$icon"; \
	done
	@$(MAKE) --no-print-directory refresh

refresh:
ifeq ($(DESTDIR):$(UPDATE_DESKTOP_CACHES),:yes)
	@if command -v update-mime-database >/dev/null && test -d "$(share)/mime"; then \
		update-mime-database "$(share)/mime"; \
	fi
	@if test -d "$(share)/icons/hicolor"; then \
		touch "$(share)/icons/hicolor" && \
		if test -f "$(share)/icons/hicolor/index.theme" && command -v gtk-update-icon-cache >/dev/null; then \
			gtk-update-icon-cache -q -t "$(share)/icons/hicolor"; \
		fi; \
	fi
endif
