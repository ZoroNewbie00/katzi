# `make` builds everything, `make editor` / `make shell` builds one piece, `make test` runs the editor + shell tests
SUBDIRS = editor shell

all: $(SUBDIRS)

$(SUBDIRS):
	$(MAKE) -C $@

test:
	$(MAKE) -C editor test
	$(MAKE) -C shell test

clean:
	for d in $(SUBDIRS); do $(MAKE) -C $$d clean; done

.PHONY: all test clean $(SUBDIRS)
