# Permafrost for the 1010music Bento. `make` lists the targets.
# DECIM=3: 16 kHz inside, brighter. DECIM=4: 12 kHz inside, longer window, about a fifth cheaper.
DECIM   ?= 4
CREATOR ?= privatepublic
SDK     := $(BENTO_SDK)
CARD    ?=
PY      := .venv/bin/python
OUT     := build
ENGINE  := src/permafrost/permafrost_engine.h
WARN    := -std=gnu99 -Wall -Wextra -Wno-unused-function -DPF_DECIM=$(DECIM)
SAN     := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
PLUGIN  := $(OUT)/Plugins/$(CREATOR)/permafrost/plugin.elf

help:
	@echo "make test              engine tests and fuzz on this computer (use -j4), no SDK needed"
	@echo "make bench             Cortex-M7 load, and ARM against desktop output (first: make venv)"
	@echo "make render IN=a.wav ARGS='memory=.8 freeze=1@10'   listen on this computer (needs ffmpeg)"
	@echo "make plugin            SDK checks, then build plugin.elf   (needs BENTO_SDK=/path/to/sdk)"
	@echo "make deploy CARD=/Volumes/NAME   build and copy to the Bento's microSD card"

test: test-behaviour test-live test-fuzz1 test-fuzz2 test-fuzz3 test-fuzz4
test-behaviour: $(OUT)/test-$(DECIM)
	@$< behaviour
test-live: $(OUT)/test-$(DECIM)
	@$< live
test-fuzz%: $(OUT)/test-$(DECIM)
	@$< fuzz $*
$(OUT)/test-$(DECIM): test/test.c $(ENGINE) src/permafrost/permafrost_pause.h src/permafrost/permafrost_live.h | $(OUT)
	$(CC) $(WARN) $(SAN) $< -o $@ -lm
$(OUT)/render-$(DECIM): test/render.c $(ENGINE) | $(OUT)
	$(CC) $(WARN) -O2 $< -o $@
$(OUT):
	@mkdir -p $@

venv:
	python3 -m venv .venv && .venv/bin/pip install -q unicorn
bench:
	@$(PY) tools/m7bench.py -DPF_DECIM=$(DECIM)
	@echo "--- Permafrost Live"; $(PY) tools/m7bench.py -DPF_DECIM=$(DECIM) -DLIVE=1

render: $(OUT)/render-$(DECIM)
	@test -n "$(IN)" || { echo "IN=file.wav is missing"; exit 1; }
	ffmpeg -v error -y -i "$(IN)" -ac 2 -ar 48000 -f s16le $(OUT)/in.raw
	$< $(OUT)/in.raw $(OUT)/out.raw $(ARGS)
	ffmpeg -v error -y -f s16le -ar 48000 -ac 2 -i $(OUT)/out.raw $(OUT)/render.wav
	@echo "wrote $(OUT)/render.wav"

sdk:
	@test -f "$(SDK)/tools/mpsdk.py" || { echo "Set BENTO_SDK to the 1010music plugin SDK folder (the one with tools/mpsdk.py). It comes from the 1010music Discord."; exit 1; }
plugin: sdk
	@rm -rf $(OUT)/stage && mkdir -p $(OUT)/stage/permafrost $(dir $(PLUGIN))
	@cp src/permafrost/permafrost.c src/permafrost/permafrost_tables.h src/permafrost/permafrost_pause.h src/permafrost/permafrost_live.h $(OUT)/stage/permafrost/
	@{ echo "#define PF_DECIM $(DECIM)"; cat $(ENGINE); } > $(OUT)/stage/permafrost/permafrost_engine.h
	python3 "$(SDK)/tools/mpsdk.py" test $(OUT)/stage/permafrost
	python3 "$(SDK)/tools/mpsdk.py" build $(OUT)/stage/permafrost --out $(OUT)/stage/out
	@cp $(OUT)/stage/out/Plugins/$(CREATOR)/permafrost/plugin.elf $(PLUGIN)
	@echo "built $(PLUGIN)"
deploy: plugin
	@tools/deploy.sh "$(PLUGIN)" "$(CARD)" "$(CREATOR)"
clean:
	rm -rf $(OUT)
.PHONY: help test venv bench render sdk plugin deploy clean
