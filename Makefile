.PHONY: check setup build smoke clean deploy restart all test status

check:
	./scripts/check_deploy.sh

setup:
	./scripts/setup_env.sh

build:
	./scripts/build.sh

smoke:
	./scripts/build.sh --smoke

clean:
	./scripts/build.sh --clean

deploy:
	./scripts/deploy.sh -y

restart:
	./scripts/deploy.sh -y --restart

all:
	./scripts/build_deploy.sh -y --restart

test:
	./scripts/test_api.sh

status:
	adb shell "sh /data/local/tmp/npu_llm/status_server.sh"
