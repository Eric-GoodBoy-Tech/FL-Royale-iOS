SHELL := /bin/bash
REPO_ROOT := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
CR_DATA_ROOT ?= $(HOME)/fl-royale-ios-data
DEVELOPER_DIR ?= $(shell xcode-select -p)
export DEVELOPER_DIR

.PHONY: app-product-device

app-product-device:
	@test -n "$(OUT)" || { printf '%s\n' 'OUT=/absolute/new/path is required' >&2; exit 2; }
	python3 "$(REPO_ROOT)scripts/build-app-product-device.py" --out "$(OUT)" --data-root "$(CR_DATA_ROOT)"
