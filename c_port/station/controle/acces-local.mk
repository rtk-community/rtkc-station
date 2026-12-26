# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-acces-local
test-acces-local: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/acces-local.py "$<" "$(ST_RUN)"
