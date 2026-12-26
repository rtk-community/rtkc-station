# SPDX-License-Identifier: AGPL-3.0-or-later
.PHONY: test-detection-service
test-detection-service: $(BUILD)/rtkc-station
	$(SCLSANS) python3 -I station/controle/detection-service.py "$<" "$(ST_RUN)"
