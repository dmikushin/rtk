// Tests for cpp/src/cmds/cloud/aws_cmd.cpp, ported from `#[cfg(test)] mod tests`
// in src/cmds/cloud/aws_cmd.rs.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "cmds/cloud/aws_cmd.hpp"
#include "cmds/system/json_cmd.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"
#include "support/fixture.hpp"

namespace aws = rtk::cmds::cloud::aws_cmd;

TEST(aws_cmd, test_snapshot_sts_identity) {
  const std::string json = R"({
    "UserId": "AIDAEXAMPLEUSERID1234",
    "Account": "123456789012",
    "Arn": "arn:aws:iam::123456789012:user/dev-user"
})";
  auto result = aws::detail::filter_sts_identity(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "AWS: 123456789012 arn:aws:iam::123456789012:user/dev-user");
  EXPECT_FALSE(result->truncated);
}

TEST(aws_cmd, test_snapshot_ec2_instances) {
  const std::string json = R"({"Reservations":[{"Instances":[{"InstanceId":"i-0a1b2c3d4e5f00001","InstanceType":"t3.micro","PrivateIpAddress":"10.0.1.10","PublicIpAddress":"54.1.2.3","VpcId":"vpc-123","SubnetId":"subnet-a","State":{"Code":16,"Name":"running"},"Tags":[{"Key":"Name","Value":"web-server-1"}],"BlockDeviceMappings":[],"SecurityGroups":[{"GroupId":"sg-001"}]},{"InstanceId":"i-0a1b2c3d4e5f00002","InstanceType":"t3.large","PrivateIpAddress":"10.0.2.20","VpcId":"vpc-123","SubnetId":"subnet-b","State":{"Code":80,"Name":"stopped"},"Tags":[{"Key":"Name","Value":"worker-1"}],"BlockDeviceMappings":[],"SecurityGroups":[{"GroupId":"sg-002"}]}]}]})";
  auto result = aws::detail::filter_ec2_instances(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "EC2: 2 instances"));
  EXPECT_TRUE(rtk::str::contains(
      result->text,
      "i-0a1b2c3d4e5f00001 running t3.micro 10.0.1.10 pub:54.1.2.3 vpc:vpc-123 subnet:subnet-a "
      "sg:[sg-001] (web-server-1)"));
  EXPECT_TRUE(
      rtk::str::contains(result->text, "i-0a1b2c3d4e5f00002 stopped t3.large 10.0.2.20"));
  EXPECT_FALSE(result->truncated);
}

TEST(aws_cmd, test_filter_sts_identity) {
  const std::string json = R"({
            "UserId": "AIDAEXAMPLE",
            "Account": "123456789012",
            "Arn": "arn:aws:iam::123456789012:user/dev"
        })";
  auto result = aws::detail::filter_sts_identity(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "AWS: 123456789012 arn:aws:iam::123456789012:user/dev");
}

TEST(aws_cmd, test_filter_sts_identity_missing_fields) {
  const std::string json = R"({})";
  auto result = aws::detail::filter_sts_identity(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "AWS: ? ?");
}

TEST(aws_cmd, test_filter_sts_identity_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_sts_identity("not json").has_value());
}

TEST(aws_cmd, test_filter_s3_ls_basic) {
  const std::string output =
      "2024-01-01 bucket1\n2024-01-02 bucket2\n2024-01-03 bucket3\n";
  auto result = aws::detail::filter_s3_ls(output);
  EXPECT_TRUE(rtk::str::contains(result.text, "bucket1"));
  EXPECT_TRUE(rtk::str::contains(result.text, "bucket3"));
  EXPECT_FALSE(result.truncated);
}

TEST(aws_cmd, test_filter_s3_ls_overflow) {
  std::vector<std::string> lines;
  for (int i = 1; i <= 50; ++i) {
    lines.push_back(fmt::format("2024-01-01 bucket{}", i));
  }
  const std::string input = rtk::str::join(lines, "\n");
  auto result = aws::detail::filter_s3_ls(input);
  EXPECT_TRUE(rtk::str::contains(result.text, "… +20 more items"));
  EXPECT_TRUE(result.truncated);
}

TEST(aws_cmd, test_filter_ec2_instances) {
  const std::string json = R"({
            "Reservations": [{
                "Instances": [{
                    "InstanceId": "i-abc123",
                    "State": {"Name": "running"},
                    "InstanceType": "t3.micro",
                    "PrivateIpAddress": "10.0.1.5",
                    "PublicIpAddress": "54.1.2.3",
                    "VpcId": "vpc-001",
                    "SubnetId": "subnet-001",
                    "SecurityGroups": [{"GroupId": "sg-001", "GroupName": "web"}],
                    "Tags": [{"Key": "Name", "Value": "web-server"}]
                }, {
                    "InstanceId": "i-def456",
                    "State": {"Name": "stopped"},
                    "InstanceType": "t3.large",
                    "PrivateIpAddress": "10.0.1.6",
                    "VpcId": "vpc-001",
                    "SubnetId": "subnet-002",
                    "SecurityGroups": [{"GroupId": "sg-002", "GroupName": "worker"}],
                    "Tags": [{"Key": "Name", "Value": "worker"}]
                }]
            }]
        })";
  auto result = aws::detail::filter_ec2_instances(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "EC2: 2 instances"));
  EXPECT_TRUE(rtk::str::contains(
      result->text,
      "i-abc123 running t3.micro 10.0.1.5 pub:54.1.2.3 vpc:vpc-001 subnet:subnet-001 sg:[sg-001] "
      "(web-server)"));
  EXPECT_TRUE(rtk::str::contains(result->text, "i-def456 stopped t3.large 10.0.1.6"));
  EXPECT_TRUE(rtk::str::contains(result->text, "sg:[sg-002]"));
}

TEST(aws_cmd, test_filter_ec2_no_name_tag) {
  const std::string json = R"({
            "Reservations": [{
                "Instances": [{
                    "InstanceId": "i-abc123",
                    "State": {"Name": "running"},
                    "InstanceType": "t3.micro",
                    "PrivateIpAddress": "10.0.1.5",
                    "Tags": []
                }]
            }]
        })";
  auto result = aws::detail::filter_ec2_instances(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "(-)"));
}

TEST(aws_cmd, test_filter_ec2_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_ec2_instances("not json").has_value());
}

TEST(aws_cmd, test_filter_ecs_list_services) {
  const std::string json = R"({
            "serviceArns": [
                "arn:aws:ecs:us-east-1:123:service/cluster/api-service",
                "arn:aws:ecs:us-east-1:123:service/cluster/worker-service"
            ]
        })";
  auto result = aws::detail::filter_ecs_list_services(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "api-service"));
  EXPECT_TRUE(rtk::str::contains(result->text, "worker-service"));
  EXPECT_FALSE(rtk::str::contains(result->text, "arn:aws"));
}

TEST(aws_cmd, test_filter_ecs_describe_services) {
  const std::string json = R"({
            "services": [{
                "serviceName": "api",
                "status": "ACTIVE",
                "runningCount": 3,
                "desiredCount": 3,
                "launchType": "FARGATE"
            }]
        })";
  auto result = aws::detail::filter_ecs_describe_services(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "api ACTIVE 3/3 (FARGATE)");
}

TEST(aws_cmd, test_filter_rds_instances) {
  const std::string json = R"({
            "DBInstances": [{
                "DBInstanceIdentifier": "mydb",
                "Engine": "postgres",
                "EngineVersion": "15.4",
                "DBInstanceClass": "db.t3.micro",
                "DBInstanceStatus": "available",
                "Endpoint": {"Address": "mydb.cluster-abc.us-east-1.rds.amazonaws.com", "Port": 5432}
            }]
        })";
  auto result = aws::detail::filter_rds_instances(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text,
            "mydb postgres 15.4 db.t3.micro available "
            "mydb.cluster-abc.us-east-1.rds.amazonaws.com:5432");
}

TEST(aws_cmd, test_filter_cfn_list_stacks) {
  const std::string json = R"({
            "StackSummaries": [{
                "StackName": "my-stack",
                "StackStatus": "CREATE_COMPLETE",
                "CreationTime": "2024-01-15T10:30:00Z"
            }, {
                "StackName": "other-stack",
                "StackStatus": "UPDATE_COMPLETE",
                "LastUpdatedTime": "2024-02-20T14:00:00Z",
                "CreationTime": "2024-01-01T00:00:00Z"
            }]
        })";
  auto result = aws::detail::filter_cfn_list_stacks(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "my-stack CREATE_COMPLETE 2024-01-15"));
  EXPECT_TRUE(rtk::str::contains(result->text, "other-stack UPDATE_COMPLETE 2024-02-20"));
}

TEST(aws_cmd, test_filter_cfn_describe_stacks_with_outputs) {
  const std::string json = R"({
            "Stacks": [{
                "StackName": "my-stack",
                "StackStatus": "CREATE_COMPLETE",
                "CreationTime": "2024-01-15T10:30:00Z",
                "Outputs": [
                    {"OutputKey": "ApiUrl", "OutputValue": "https://api.example.com"},
                    {"OutputKey": "BucketName", "OutputValue": "my-bucket"}
                ]
            }]
        })";
  auto result = aws::detail::filter_cfn_describe_stacks(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "my-stack CREATE_COMPLETE 2024-01-15"));
  EXPECT_TRUE(rtk::str::contains(result->text, "ApiUrl=https://api.example.com"));
  EXPECT_TRUE(rtk::str::contains(result->text, "BucketName=my-bucket"));
}

TEST(aws_cmd, test_filter_cfn_describe_stacks_no_outputs) {
  const std::string json = R"({
            "Stacks": [{
                "StackName": "my-stack",
                "StackStatus": "CREATE_COMPLETE",
                "CreationTime": "2024-01-15T10:30:00Z"
            }]
        })";
  auto result = aws::detail::filter_cfn_describe_stacks(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "my-stack CREATE_COMPLETE 2024-01-15"));
  EXPECT_FALSE(rtk::str::contains(result->text, "="));
}

TEST(aws_cmd, test_ec2_token_savings) {
  const std::string json = R"({
    "Reservations": [{
        "ReservationId": "r-001",
        "OwnerId": "123456789012",
        "Groups": [],
        "Instances": [{
            "InstanceId": "i-0a1b2c3d4e5f00001",
            "ImageId": "ami-0abcdef1234567890",
            "InstanceType": "t3.micro",
            "KeyName": "my-key-pair",
            "LaunchTime": "2024-01-15T10:30:00+00:00",
            "Placement": { "AvailabilityZone": "us-east-1a", "GroupName": "", "Tenancy": "default" },
            "PrivateDnsName": "ip-10-0-1-10.ec2.internal",
            "PrivateIpAddress": "10.0.1.10",
            "PublicDnsName": "ec2-54-0-0-10.compute-1.amazonaws.com",
            "PublicIpAddress": "54.0.0.10",
            "State": { "Code": 16, "Name": "running" },
            "SubnetId": "subnet-0abc123def456001",
            "VpcId": "vpc-0abc123def456001",
            "Architecture": "x86_64",
            "BlockDeviceMappings": [{ "DeviceName": "/dev/xvda", "Ebs": { "AttachTime": "2024-01-15T10:30:05+00:00", "DeleteOnTermination": true, "Status": "attached", "VolumeId": "vol-001" } }],
            "EbsOptimized": false,
            "EnaSupport": true,
            "Hypervisor": "xen",
            "NetworkInterfaces": [{ "NetworkInterfaceId": "eni-001", "PrivateIpAddress": "10.0.1.10", "Status": "in-use" }],
            "RootDeviceName": "/dev/xvda",
            "RootDeviceType": "ebs",
            "SecurityGroups": [{ "GroupId": "sg-001", "GroupName": "web-server-sg" }],
            "SourceDestCheck": true,
            "Tags": [{ "Key": "Name", "Value": "web-server-1" }, { "Key": "Environment", "Value": "production" }, { "Key": "Team", "Value": "backend" }],
            "VirtualizationType": "hvm",
            "CpuOptions": { "CoreCount": 1, "ThreadsPerCore": 2 },
            "MetadataOptions": { "State": "applied", "HttpTokens": "required", "HttpEndpoint": "enabled" }
        }]
    }]
})";
  auto result = aws::detail::filter_ec2_instances(json);
  ASSERT_TRUE(result.has_value());
  size_t input_tokens = rtk::core::utils::count_tokens(json);
  size_t output_tokens = rtk::core::utils::count_tokens(result->text);
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 60.0)
      << fmt::format("EC2 filter: expected >=60% savings, got {:.1f}%", savings);
}

TEST(aws_cmd, test_sts_token_savings) {
  const std::string json = R"({
    "UserId": "AIDAEXAMPLEUSERID1234",
    "Account": "123456789012",
    "Arn": "arn:aws:iam::123456789012:user/dev-user"
})";
  auto result = aws::detail::filter_sts_identity(json);
  ASSERT_TRUE(result.has_value());
  size_t input_tokens = rtk::core::utils::count_tokens(json);
  size_t output_tokens = rtk::core::utils::count_tokens(result->text);
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 60.0)
      << fmt::format("STS identity filter: expected >=60% savings, got {:.1f}%", savings);
}

TEST(aws_cmd, test_rds_overflow) {
  std::vector<std::string> dbs;
  for (int i = 1; i <= 25; ++i) {
    dbs.push_back(fmt::format(
        R"({{"DBInstanceIdentifier": "db-{}", "Engine": "postgres", "EngineVersion": "15.4", "DBInstanceClass": "db.t3.micro", "DBInstanceStatus": "available"}})",
        i));
  }
  const std::string json = fmt::format(R"({{"DBInstances": [{}]}})", rtk::str::join(dbs, ","));
  auto result = aws::detail::filter_rds_instances(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "… +5 more instances"));
  EXPECT_TRUE(result->truncated);
}

// === P0 filter tests ===

TEST(aws_cmd, test_filter_logs_events) {
  const std::string json = R"({
            "events": [
                {"timestamp": 1705312200000, "message": "INFO: Starting service\n", "ingestionTime": 1705312201000},
                {"timestamp": 1705312260000, "message": "ERROR: Connection refused\n", "ingestionTime": 1705312261000},
                {"timestamp": 1705312320000, "message": "{\"level\":\"warn\",\"msg\":\"retrying\"}\n", "ingestionTime": 1705312321000}
            ],
            "nextForwardToken": "f/1234567890abcdef1234567890abcdef",
            "nextBackwardToken": "b/1234567890abcdef1234567890abcdef"
        })";
  auto result = aws::detail::filter_logs_events(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "INFO: Starting service"));
  EXPECT_TRUE(rtk::str::contains(result->text, "ERROR: Connection refused"));
  // JSON log message should be compacted to single line
  EXPECT_TRUE(rtk::str::contains(result->text, "retrying"));
  // Pagination tokens should NOT appear
  EXPECT_FALSE(rtk::str::contains(result->text, "nextForwardToken"));
  EXPECT_FALSE(rtk::str::contains(result->text, "f/1234567890"));
  EXPECT_FALSE(result->truncated);
}

TEST(aws_cmd, test_filter_logs_events_truncation) {
  std::vector<std::string> events;
  for (int i = 0; i < 60; ++i) {
    events.push_back(fmt::format(
        R"({{"timestamp": {}, "message": "line {}", "ingestionTime": {}}})",
        static_cast<int64_t>(1705312200000LL + static_cast<int64_t>(i) * 1000), i,
        static_cast<int64_t>(1705312200000LL + static_cast<int64_t>(i) * 1000 + 100)));
  }
  const std::string json = fmt::format(R"({{"events": [{}]}})", rtk::str::join(events, ","));
  auto result = aws::detail::filter_logs_events(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "… +10 more events"));
  EXPECT_TRUE(result->truncated);
}

TEST(aws_cmd, test_filter_logs_events_token_savings) {
  std::vector<std::string> events;
  for (int i = 0; i < 20; ++i) {
    events.push_back(fmt::format(
        R"({{"timestamp": {}, "message": "2024-01-15T10:30:{:02}Z INFO [com.example.service.Handler] Processing request id={} user=admin@example.com action=GET /api/v1/items?limit=100&offset=0 duration={}ms", "ingestionTime": {}}})",
        static_cast<int64_t>(1705312200000LL + static_cast<int64_t>(i) * 1000), i, 1000 + i,
        50 + i * 10,
        static_cast<int64_t>(1705312200000LL + static_cast<int64_t>(i) * 1000 + 100)));
  }
  const std::string json = fmt::format(
      R"({{"events": [{}], "nextForwardToken": "f/abcdef1234567890abcdef1234567890abcdef1234567890", "nextBackwardToken": "b/abcdef1234567890abcdef1234567890abcdef1234567890"}})",
      rtk::str::join(events, ","));
  auto result = aws::detail::filter_logs_events(json);
  ASSERT_TRUE(result.has_value());
  size_t input_tokens = rtk::core::utils::count_tokens(json);
  size_t output_tokens = rtk::core::utils::count_tokens(result->text);
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  // Logs savings come from stripping ingestionTime, pagination tokens, and JSON keys.
  // With realistic fixtures the savings are modest per-event but the pagination
  // tokens alone save ~20 tokens each.
  EXPECT_GE(savings, 15.0)
      << fmt::format("Logs filter: expected >=15% savings, got {:.1f}%", savings);
}

TEST(aws_cmd, test_filter_logs_events_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_logs_events("not json").has_value());
}

TEST(aws_cmd, test_filter_cfn_events) {
  const std::string json = R"({
            "StackEvents": [
                {
                    "Timestamp": "2024-01-15T10:30:00Z",
                    "LogicalResourceId": "MyBucket",
                    "ResourceType": "AWS::S3::Bucket",
                    "ResourceStatus": "CREATE_FAILED",
                    "ResourceStatusReason": "Bucket already exists",
                    "ResourceProperties": "{\"BucketName\":\"my-bucket\",\"VersioningConfiguration\":{\"Status\":\"Enabled\"},\"Tags\":[{\"Key\":\"Env\",\"Value\":\"prod\"}]}"
                },
                {
                    "Timestamp": "2024-01-15T10:29:00Z",
                    "LogicalResourceId": "MyVpc",
                    "ResourceType": "AWS::EC2::VPC",
                    "ResourceStatus": "CREATE_COMPLETE",
                    "ResourceProperties": "{\"CidrBlock\":\"10.0.0.0/16\"}"
                },
                {
                    "Timestamp": "2024-01-15T10:28:00Z",
                    "LogicalResourceId": "MyStack",
                    "ResourceType": "AWS::CloudFormation::Stack",
                    "ResourceStatus": "ROLLBACK_IN_PROGRESS",
                    "ResourceStatusReason": "The following resource(s) failed to create: [MyBucket]"
                }
            ]
        })";
  auto result = aws::detail::filter_cfn_events(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "3 events"));
  EXPECT_TRUE(rtk::str::contains(result->text, "2 failed"));
  EXPECT_TRUE(rtk::str::contains(result->text, "1 successful"));
  EXPECT_TRUE(rtk::str::contains(result->text, "FAILURES"));
  EXPECT_TRUE(rtk::str::contains(result->text, "MyBucket"));
  EXPECT_TRUE(rtk::str::contains(result->text, "Bucket already exists"));
  // ResourceProperties should NOT appear
  EXPECT_FALSE(rtk::str::contains(result->text, "BucketName"));
  EXPECT_FALSE(rtk::str::contains(result->text, "CidrBlock"));
  // AWS:: prefix stripped from resource type
  EXPECT_TRUE(rtk::str::contains(result->text, "S3::Bucket"));
  EXPECT_FALSE(rtk::str::contains(result->text, "AWS::S3"));
}

TEST(aws_cmd, test_filter_cfn_events_token_savings) {
  const std::string json = R"({
            "StackEvents": [
                {"Timestamp": "2024-01-15T10:30:00Z", "LogicalResourceId": "Res1", "ResourceType": "AWS::Lambda::Function", "ResourceStatus": "CREATE_FAILED", "ResourceStatusReason": "Error", "ResourceProperties": "{\"FunctionName\":\"my-fn\",\"Runtime\":\"python3.12\",\"Handler\":\"index.handler\",\"MemorySize\":512,\"Timeout\":30,\"Role\":\"arn:aws:iam::123:role/my-role\",\"Environment\":{\"Variables\":{\"TABLE\":\"my-table\"}}}"},
                {"Timestamp": "2024-01-15T10:29:00Z", "LogicalResourceId": "Res2", "ResourceType": "AWS::EC2::VPC", "ResourceStatus": "CREATE_COMPLETE", "ResourceProperties": "{\"CidrBlock\":\"10.0.0.0/16\",\"EnableDnsSupport\":true,\"EnableDnsHostnames\":true}"},
                {"Timestamp": "2024-01-15T10:28:00Z", "LogicalResourceId": "Res3", "ResourceType": "AWS::S3::Bucket", "ResourceStatus": "CREATE_COMPLETE", "ResourceProperties": "{\"BucketName\":\"my-bucket\",\"VersioningConfiguration\":{\"Status\":\"Enabled\"}}"}
            ]
        })";
  auto result = aws::detail::filter_cfn_events(json);
  ASSERT_TRUE(result.has_value());
  size_t input_tokens = rtk::core::utils::count_tokens(json);
  size_t output_tokens = rtk::core::utils::count_tokens(result->text);
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  // Real CF deployments have 30+ events with huge ResourceProperties
  // (stringified JSON). Small fixture shows ~46% but real-world is 90%+.
  EXPECT_GE(savings, 40.0)
      << fmt::format("CFN events filter: expected >=40% savings, got {:.1f}%", savings);
}

TEST(aws_cmd, test_filter_lambda_list) {
  const std::string json = R"({
            "Functions": [
                {"FunctionName": "my-api", "Runtime": "python3.12", "MemorySize": 512, "Timeout": 30, "State": "Active", "Environment": {"Variables": {"SECRET_KEY": "s3cr3t", "DB_PASSWORD": "hunter2"}}},
                {"FunctionName": "my-worker", "Runtime": "nodejs20.x", "MemorySize": 256, "Timeout": 60, "State": "Active"}
            ]
        })";
  auto result = aws::detail::filter_lambda_list(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "my-api python3.12 512MB 30s Active"));
  EXPECT_TRUE(rtk::str::contains(result->text, "my-worker nodejs20.x 256MB 60s Active"));
  // SECURITY: secrets must NOT appear
  EXPECT_FALSE(rtk::str::contains(result->text, "SECRET_KEY"));
  EXPECT_FALSE(rtk::str::contains(result->text, "s3cr3t"));
  EXPECT_FALSE(rtk::str::contains(result->text, "DB_PASSWORD"));
  EXPECT_FALSE(rtk::str::contains(result->text, "hunter2"));
  EXPECT_FALSE(result->truncated);
}

TEST(aws_cmd, test_filter_lambda_list_token_savings) {
  const std::string json = R"({
            "Functions": [
                {"FunctionName": "fn-1", "FunctionArn": "arn:aws:lambda:us-east-1:123:function:fn-1", "Runtime": "python3.12", "Role": "arn:aws:iam::123:role/role-1", "Handler": "index.handler", "CodeSize": 5242880, "Description": "A function", "Timeout": 30, "MemorySize": 512, "LastModified": "2024-01-15T10:30:00.000+0000", "CodeSha256": "abc123def456", "Version": "$LATEST", "TracingConfig": {"Mode": "Active"}, "RevisionId": "rev-123", "State": "Active", "LastUpdateStatus": "Successful", "PackageType": "Zip", "Architectures": ["x86_64"], "EphemeralStorage": {"Size": 512}, "Environment": {"Variables": {"TABLE_NAME": "my-table", "API_KEY": "secret-api-key-12345"}}}
            ]
        })";
  auto result = aws::detail::filter_lambda_list(json);
  ASSERT_TRUE(result.has_value());
  size_t input_tokens = rtk::core::utils::count_tokens(json);
  size_t output_tokens = rtk::core::utils::count_tokens(result->text);
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 60.0)
      << fmt::format("Lambda list filter: expected >=60% savings, got {:.1f}%", savings);
}

TEST(aws_cmd, test_filter_lambda_get) {
  const std::string json = R"({
            "Configuration": {
                "FunctionName": "my-api",
                "Runtime": "python3.12",
                "Handler": "app.handler",
                "MemorySize": 512,
                "Timeout": 30,
                "State": "Active",
                "LastModified": "2024-01-15T10:30:00.000+0000",
                "Environment": {"Variables": {"SECRET": "hunter2"}},
                "Layers": [
                    {"Arn": "arn:aws:lambda:us-east-1:123:layer:my-layer:5"},
                    {"Arn": "arn:aws:lambda:us-east-1:123:layer:common-utils:3"}
                ]
            },
            "Code": {"Location": "https://awslambda-us-east-1-tasks.s3.amazonaws.com/snapshots/123/my-func?versionId=abc&X-Amz-Security-Token=very-long-token"},
            "Tags": {"Team": "backend"}
        })";
  auto result = aws::detail::filter_lambda_get(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text,
                                 "my-api python3.12 app.handler 512MB 30s Active 2024-01-15"));
  EXPECT_TRUE(rtk::str::contains(result->text, "layers: my-layer:5, common-utils:3"));
  // SECURITY
  EXPECT_FALSE(rtk::str::contains(result->text, "SECRET"));
  EXPECT_FALSE(rtk::str::contains(result->text, "hunter2"));
  EXPECT_FALSE(rtk::str::contains(result->text, "awslambda"));
  EXPECT_FALSE(rtk::str::contains(result->text, "X-Amz-Security-Token"));
}

TEST(aws_cmd, test_filter_lambda_get_no_layers) {
  const std::string json = R"({
            "Configuration": {
                "FunctionName": "simple-fn",
                "Runtime": "nodejs20.x",
                "Handler": "index.handler",
                "MemorySize": 128,
                "Timeout": 10,
                "State": "Active",
                "LastModified": "2024-02-20T14:00:00.000+0000"
            },
            "Code": {"Location": "https://example.com/code"}
        })";
  auto result = aws::detail::filter_lambda_get(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "simple-fn"));
  EXPECT_FALSE(rtk::str::contains(result->text, "layers"));
}

TEST(aws_cmd, test_filter_lambda_list_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_lambda_list("not json").has_value());
}

TEST(aws_cmd, test_filter_cfn_events_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_cfn_events("not json").has_value());
}

// === P1 filter tests ===

TEST(aws_cmd, test_filter_iam_roles) {
  const std::string json = R"({
            "Roles": [
                {"RoleName": "admin-role", "CreateDate": "2024-01-15T10:30:00Z", "Description": "Admin access", "AssumeRolePolicyDocument": "{\"Version\":\"2012-10-17\",\"Statement\":[{\"Effect\":\"Allow\",\"Principal\":{\"Service\":\"lambda.amazonaws.com\"},\"Action\":\"sts:AssumeRole\"}]}"},
                {"RoleName": "lambda-exec", "CreateDate": "2024-02-20T14:00:00Z", "AssumeRolePolicyDocument": "{\"Version\":\"2012-10-17\",\"Statement\":[{\"Effect\":\"Allow\",\"Principal\":{\"Service\":\"lambda.amazonaws.com\"},\"Action\":\"sts:AssumeRole\"}]}"}
            ]
        })";
  auto result = aws::detail::filter_iam_roles(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(
      result->text, "admin-role 2024-01-15 [Admin access] assume:[lambda.amazonaws.com]"));
  EXPECT_TRUE(rtk::str::contains(result->text,
                                 "lambda-exec 2024-02-20 assume:[lambda.amazonaws.com]"));
  // Full policy JSON should NOT appear, only extracted principals
  EXPECT_FALSE(rtk::str::contains(result->text, "Statement"));
  EXPECT_FALSE(rtk::str::contains(result->text, "Version"));
}

TEST(aws_cmd, test_filter_iam_roles_token_savings) {
  const std::string json = R"({
            "Roles": [
                {"RoleName": "role-1", "RoleId": "AROA1234567890", "Arn": "arn:aws:iam::123:role/role-1", "Path": "/", "CreateDate": "2024-01-15T10:30:00Z", "MaxSessionDuration": 3600, "Description": "Test role", "AssumeRolePolicyDocument": "{\"Version\":\"2012-10-17\",\"Statement\":[{\"Effect\":\"Allow\",\"Principal\":{\"Service\":\"lambda.amazonaws.com\"},\"Action\":\"sts:AssumeRole\"}]}", "Tags": [{"Key": "Team", "Value": "backend"}]}
            ]
        })";
  auto result = aws::detail::filter_iam_roles(json);
  ASSERT_TRUE(result.has_value());
  size_t input_tokens = rtk::core::utils::count_tokens(json);
  size_t output_tokens = rtk::core::utils::count_tokens(result->text);
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 60.0)
      << fmt::format("IAM roles filter: expected >=60% savings, got {:.1f}%", savings);
}

TEST(aws_cmd, test_filter_iam_users) {
  const std::string json = R"({
            "Users": [
                {"UserName": "alice", "UserId": "AIDA1234", "Arn": "arn:aws:iam::123:user/alice", "Path": "/", "CreateDate": "2024-01-15T10:30:00Z"},
                {"UserName": "bob", "UserId": "AIDA5678", "Arn": "arn:aws:iam::123:user/bob", "Path": "/", "CreateDate": "2024-02-20T14:00:00Z"}
            ]
        })";
  auto result = aws::detail::filter_iam_users(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "alice created:2024-01-15"));
  EXPECT_TRUE(rtk::str::contains(result->text, "bob created:2024-02-20"));
  EXPECT_FALSE(rtk::str::contains(result->text, "AIDA"));
  EXPECT_FALSE(rtk::str::contains(result->text, "arn:aws"));
}

TEST(aws_cmd, test_filter_dynamodb_items) {
  const std::string json = R"({
            "Items": [
                {"id": {"S": "user-1"}, "name": {"S": "Alice"}, "age": {"N": "30"}, "active": {"BOOL": true}},
                {"id": {"S": "user-2"}, "name": {"S": "Bob"}, "scores": {"L": [{"N": "100"}, {"N": "95"}]}, "meta": {"M": {"role": {"S": "admin"}}}}
            ],
            "Count": 2,
            "ScannedCount": 100
        })";
  auto result = aws::detail::filter_dynamodb_items(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "Count: 2/100"));
  // Type wrappers should be unwrapped
  EXPECT_TRUE(rtk::str::contains(result->text, "\"Alice\""));
  EXPECT_TRUE(rtk::str::contains(result->text, "\"Bob\""));
  EXPECT_FALSE(rtk::str::contains(result->text, R"("S")"));
  EXPECT_FALSE(rtk::str::contains(result->text, R"("N")"));
  EXPECT_FALSE(rtk::str::contains(result->text, R"("BOOL")"));
  // Nested types should be unwrapped too
  EXPECT_TRUE(rtk::str::contains(result->text, "\"admin\""));
}

TEST(aws_cmd, test_filter_dynamodb_token_savings) {
  const std::string json = R"({
            "Items": [
                {"pk": {"S": "USER#1"}, "sk": {"S": "PROFILE"}, "name": {"S": "Alice"}, "email": {"S": "alice@example.com"}, "age": {"N": "30"}, "active": {"BOOL": true}, "tags": {"SS": ["admin", "user"]}, "meta": {"M": {"role": {"S": "admin"}, "team": {"S": "backend"}}}, "scores": {"L": [{"N": "100"}, {"N": "95"}, {"N": "88"}]}},
                {"pk": {"S": "USER#2"}, "sk": {"S": "PROFILE"}, "name": {"S": "Bob"}, "email": {"S": "bob@example.com"}, "age": {"N": "25"}, "active": {"BOOL": false}, "tags": {"SS": ["user"]}, "meta": {"M": {"role": {"S": "viewer"}, "team": {"S": "frontend"}}}, "scores": {"L": [{"N": "80"}, {"N": "75"}]}}
            ],
            "Count": 2,
            "ScannedCount": 2
        })";
  auto result = aws::detail::filter_dynamodb_items(json);
  ASSERT_TRUE(result.has_value());
  size_t input_tokens = rtk::core::utils::count_tokens(json);
  size_t output_tokens = rtk::core::utils::count_tokens(result->text);
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 30.0)
      << fmt::format("DynamoDB filter: expected >=30% savings, got {:.1f}%", savings);
}

TEST(aws_cmd, test_filter_dynamodb_null_type) {
  const std::string json = R"({
            "Items": [{"id": {"S": "1"}, "deleted_at": {"NULL": true}}],
            "Count": 1,
            "ScannedCount": 1
        })";
  auto result = aws::detail::filter_dynamodb_items(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "null"));
  EXPECT_FALSE(rtk::str::contains(result->text, "NULL"));
}

TEST(aws_cmd, test_filter_ecs_tasks) {
  const std::string json = R"({
            "tasks": [
                {
                    "taskArn": "arn:aws:ecs:us-east-1:123:task/my-cluster/abc123def456",
                    "lastStatus": "RUNNING",
                    "desiredStatus": "RUNNING",
                    "containers": [
                        {"name": "web", "lastStatus": "RUNNING"},
                        {"name": "sidecar", "lastStatus": "RUNNING"}
                    ],
                    "attachments": [{"id": "eni-123", "type": "ElasticNetworkInterface", "status": "ATTACHED", "details": []}],
                    "overrides": {"containerOverrides": []}
                },
                {
                    "taskArn": "arn:aws:ecs:us-east-1:123:task/my-cluster/def789ghi012",
                    "lastStatus": "STOPPED",
                    "stoppedReason": "Essential container in task exited",
                    "containers": [
                        {"name": "worker", "lastStatus": "STOPPED", "exitCode": 1}
                    ],
                    "attachments": [],
                    "overrides": {}
                }
            ]
        })";
  auto result = aws::detail::filter_ecs_tasks(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(
      result->text, "abc123def456 RUNNING containers:[web:RUNNING, sidecar:RUNNING]"));
  EXPECT_TRUE(rtk::str::contains(
      result->text, "def789ghi012 STOPPED containers:[worker:STOPPED(exit:1)]"));
  EXPECT_TRUE(
      rtk::str::contains(result->text, "reason:Essential container in task exited"));
  // Attachments and overrides should NOT appear
  EXPECT_FALSE(rtk::str::contains(result->text, "ElasticNetworkInterface"));
  EXPECT_FALSE(rtk::str::contains(result->text, "containerOverrides"));
}

TEST(aws_cmd, test_filter_iam_roles_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_iam_roles("not json").has_value());
}

TEST(aws_cmd, test_filter_dynamodb_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_dynamodb_items("not json").has_value());
}

TEST(aws_cmd, test_filter_ecs_tasks_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_ecs_tasks("not json").has_value());
}

// === P2 filter tests ===

TEST(aws_cmd, test_filter_security_groups) {
  const std::string json = R"({
            "SecurityGroups": [{
                "GroupName": "web-sg",
                "GroupId": "sg-001",
                "IpPermissions": [
                    {"IpProtocol": "tcp", "FromPort": 443, "ToPort": 443, "IpRanges": [{"CidrIp": "0.0.0.0/0"}], "Ipv6Ranges": [], "UserIdGroupPairs": []},
                    {"IpProtocol": "tcp", "FromPort": 22, "ToPort": 22, "IpRanges": [{"CidrIp": "10.0.0.0/8"}], "Ipv6Ranges": [], "UserIdGroupPairs": []}
                ],
                "IpPermissionsEgress": [
                    {"IpProtocol": "-1", "IpRanges": [{"CidrIp": "0.0.0.0/0"}], "Ipv6Ranges": [], "UserIdGroupPairs": []}
                ]
            }]
        })";
  auto result = aws::detail::filter_security_groups(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "web-sg (sg-001)"));
  EXPECT_TRUE(rtk::str::contains(result->text, "tcp/443<-0.0.0.0/0"));
  EXPECT_TRUE(rtk::str::contains(result->text, "tcp/22<-10.0.0.0/8"));
  EXPECT_TRUE(rtk::str::contains(result->text, "all<-0.0.0.0/0"));
}

TEST(aws_cmd, test_filter_security_groups_token_savings) {
  const std::string json = R"({
            "SecurityGroups": [{
                "GroupName": "web-sg", "GroupId": "sg-001", "Description": "Web server security group", "VpcId": "vpc-001", "OwnerId": "123456789012",
                "IpPermissions": [
                    {"IpProtocol": "tcp", "FromPort": 443, "ToPort": 443, "IpRanges": [{"CidrIp": "0.0.0.0/0", "Description": "HTTPS from anywhere"}], "Ipv6Ranges": [{"CidrIpv6": "::/0", "Description": "HTTPS IPv6"}], "PrefixListIds": [], "UserIdGroupPairs": []},
                    {"IpProtocol": "tcp", "FromPort": 80, "ToPort": 80, "IpRanges": [{"CidrIp": "0.0.0.0/0", "Description": "HTTP from anywhere"}], "Ipv6Ranges": [], "PrefixListIds": [], "UserIdGroupPairs": []}
                ],
                "IpPermissionsEgress": [{"IpProtocol": "-1", "IpRanges": [{"CidrIp": "0.0.0.0/0"}], "Ipv6Ranges": [{"CidrIpv6": "::/0"}], "PrefixListIds": [], "UserIdGroupPairs": []}],
                "Tags": [{"Key": "Name", "Value": "web-sg"}, {"Key": "Environment", "Value": "production"}]
            }]
        })";
  auto result = aws::detail::filter_security_groups(json);
  ASSERT_TRUE(result.has_value());
  size_t input_tokens = rtk::core::utils::count_tokens(json);
  size_t output_tokens = rtk::core::utils::count_tokens(result->text);
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 60.0) << fmt::format("SG filter: expected >=60% savings, got {:.1f}%", savings);
}

TEST(aws_cmd, test_filter_s3_objects) {
  const std::string json = R"({
            "Contents": [
                {"Key": "data/users.csv", "Size": 5242880, "LastModified": "2024-01-15T10:30:00Z", "ETag": "\"abc123\"", "StorageClass": "STANDARD"},
                {"Key": "logs/app.log", "Size": 1024, "LastModified": "2024-02-20T14:00:00Z", "ETag": "\"def456\"", "StorageClass": "STANDARD"}
            ]
        })";
  auto result = aws::detail::filter_s3_objects(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "data/users.csv 5.0 MB 2024-01-15"));
  EXPECT_TRUE(rtk::str::contains(result->text, "logs/app.log 1.0 KB 2024-02-20"));
  // ETag and StorageClass should NOT appear
  EXPECT_FALSE(rtk::str::contains(result->text, "abc123"));
  EXPECT_FALSE(rtk::str::contains(result->text, "STANDARD"));
}

TEST(aws_cmd, test_filter_eks_cluster) {
  const std::string json = R"({
            "cluster": {
                "name": "my-cluster",
                "status": "ACTIVE",
                "version": "1.28",
                "endpoint": "https://ABC123.gr7.us-east-1.eks.amazonaws.com",
                "certificateAuthority": {"data": "LS0tLS1CRUdJTiBDRVJUSUZJQ0FURS0tLS0tCk1JSUN5RENDQWJDZ0F3SUJBZ0lCQURBTkJna3Foa2lHOXcwQkFRc0ZBREFWTVJNd0VRWURWUVFERXdwcmRXSmwKY21...VERY_LONG_BASE64_CERT_DATA"},
                "logging": {"clusterLogging": [{"types": ["api","audit","authenticator","controllerManager","scheduler"], "enabled": true}]},
                "platformVersion": "eks.5"
            }
        })";
  auto result = aws::detail::filter_eks_cluster(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(
      result->text, "my-cluster ACTIVE k8s/1.28 https://ABC123.gr7.us-east-1.eks.amazonaws.com"));
  // certificateAuthority should NOT appear
  EXPECT_FALSE(rtk::str::contains(result->text, "LS0tLS1CRUdJTi"));
  EXPECT_FALSE(rtk::str::contains(result->text, "VERY_LONG"));
}

TEST(aws_cmd, test_filter_sqs_messages) {
  const std::string json = R"({
            "Messages": [
                {
                    "MessageId": "12345678-abcd-efgh-ijkl-1234567890ab",
                    "ReceiptHandle": "AQEBwJnKyrHigUMZj6rYigCgxlaS3SLy0a...VERY_LONG_RECEIPT_HANDLE_200_CHARS_OF_OPAQUE_GARBAGE_THAT_NOBODY_NEEDS",
                    "MD5OfBody": "abc123",
                    "Body": "{\"orderId\": 42, \"status\": \"pending\"}"
                }
            ]
        })";
  auto result = aws::detail::filter_sqs_messages(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "12345678"));
  EXPECT_TRUE(rtk::str::contains(result->text, "orderId"));
  // ReceiptHandle should NOT appear
  EXPECT_FALSE(rtk::str::contains(result->text, "AQEBwJnK"));
  EXPECT_FALSE(rtk::str::contains(result->text, "OPAQUE_GARBAGE"));
  EXPECT_FALSE(rtk::str::contains(result->text, "MD5OfBody"));
}

TEST(aws_cmd, test_filter_security_groups_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_security_groups("not json").has_value());
}

TEST(aws_cmd, test_filter_s3_objects_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_s3_objects("not json").has_value());
}

TEST(aws_cmd, test_filter_eks_cluster_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_eks_cluster("not json").has_value());
}

TEST(aws_cmd, test_filter_sqs_messages_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_sqs_messages("not json").has_value());
}

TEST(aws_cmd, test_filter_dynamodb_get_item) {
  const std::string json = R"({
            "Item": {
                "id": {"N": "123"},
                "name": {"S": "test-item"},
                "price": {"N": "19.99"},
                "tags": {"L": [{"S": "new"}, {"S": "sale"}]},
                "metadata": {"M": {"key": {"S": "value"}}}
            },
            "ConsumedCapacity": {
                "CapacityUnits": 1.0
            }
        })";
  auto result = aws::detail::filter_dynamodb_get_item(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, R"("id":123)"));
  EXPECT_TRUE(rtk::str::contains(result->text, R"("name":"test-item")"));
  EXPECT_TRUE(rtk::str::contains(result->text, "Capacity: 1 RCU"));
}

TEST(aws_cmd, test_filter_dynamodb_get_item_no_item) {
  const std::string json = R"({})";
  EXPECT_FALSE(aws::detail::filter_dynamodb_get_item(json).has_value());
}

TEST(aws_cmd, test_filter_dynamodb_get_item_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_dynamodb_get_item("not json").has_value());
}

TEST(aws_cmd, test_filter_logs_query_results) {
  const std::string json = R"({
            "status": "Complete",
            "results": [
                [
                    {"field": "@timestamp", "value": "2024-01-01 12:00:00"},
                    {"field": "@message", "value": "Error occurred"},
                    {"field": "@ptr", "value": "internal-pointer"}
                ],
                [
                    {"field": "@timestamp", "value": "2024-01-01 12:01:00"},
                    {"field": "@message", "value": "Another error"}
                ]
            ]
        })";
  auto result = aws::detail::filter_logs_query_results(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "Status: Complete"));
  EXPECT_TRUE(rtk::str::contains(result->text, "@timestamp=2024-01-01 12:00:00"));
  EXPECT_TRUE(rtk::str::contains(result->text, "@message=Error occurred"));
  EXPECT_FALSE(rtk::str::contains(result->text, "@ptr"));  // Should be filtered out
}

TEST(aws_cmd, test_filter_logs_query_results_empty) {
  const std::string json = R"({"status": "Complete", "results": []})";
  auto result = aws::detail::filter_logs_query_results(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "Status: Complete");
}

TEST(aws_cmd, test_filter_logs_query_results_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_logs_query_results("not json").has_value());
}

TEST(aws_cmd, test_filter_s3_transfer_short_output) {
  const std::string output = "upload: file1.txt to s3://bucket/file1.txt\n";
  auto result = aws::detail::filter_s3_transfer(output);
  // Short output passes through unchanged
  EXPECT_EQ(result.text, output);
}

TEST(aws_cmd, test_filter_s3_transfer_with_operations) {
  const std::string output =
      "upload: file1.txt to s3://bucket/file1.txt\n"
      "upload: file2.txt to s3://bucket/file2.txt\n"
      "download: s3://bucket/file3.txt to file3.txt\n"
      "delete: s3://bucket/old.txt\n"
      "upload: file4.txt to s3://bucket/file4.txt\n"
      "upload: file5.txt to s3://bucket/file5.txt\n"
      "download: s3://bucket/file6.txt to file6.txt\n"
      "copy: s3://bucket/a.txt to s3://bucket/b.txt\n"
      "error: failed to upload file7.txt\n"
      "upload: file8.txt to s3://bucket/file8.txt\n"
      "upload: file9.txt to s3://bucket/file9.txt\n"
      "upload: file10.txt to s3://bucket/file10.txt\n";
  auto result = aws::detail::filter_s3_transfer(output);
  EXPECT_TRUE(rtk::str::contains(result.text, "7 uploaded"));
  EXPECT_TRUE(rtk::str::contains(result.text, "2 downloaded"));
  EXPECT_TRUE(rtk::str::contains(result.text, "1 deleted"));
  EXPECT_TRUE(rtk::str::contains(result.text, "1 copied"));
  EXPECT_TRUE(rtk::str::contains(result.text, "1 errors"));
  EXPECT_TRUE(rtk::str::contains(result.text, "error: failed to upload file7.txt"));
}

TEST(aws_cmd, test_filter_secrets_get) {
  const std::string json = R"({
            "Name": "my-secret",
            "SecretString": "{\"username\":\"admin\",\"password\":\"secret123\"}",
            "ARN": "arn:aws:secretsmanager:us-east-1:123456789012:secret:my-secret-AbCdEf",
            "VersionId": "version-uuid",
            "CreatedDate": "2024-01-01T00:00:00Z"
        })";
  auto result = aws::detail::filter_secrets_get(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "Name: my-secret"));
  EXPECT_TRUE(rtk::str::contains(result->text,
                                 R"({"username":"admin","password":"secret123"})"));
  EXPECT_FALSE(rtk::str::contains(result->text, "ARN"));
  EXPECT_FALSE(rtk::str::contains(result->text, "VersionId"));
}

TEST(aws_cmd, test_filter_secrets_get_plain_text) {
  const std::string json = R"({
            "Name": "my-secret",
            "SecretString": "plain-text-password"
        })";
  auto result = aws::detail::filter_secrets_get(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "Name: my-secret"));
  EXPECT_TRUE(rtk::str::contains(result->text, "Secret: plain-text-password"));
}

TEST(aws_cmd, test_filter_secrets_get_invalid_json) {
  EXPECT_FALSE(aws::detail::filter_secrets_get("not json").has_value());
}

TEST(aws_cmd, test_dynamodb_n_type_parsing) {
  // Test i64
  const std::string json = R"({"N": "123"})";
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json);
  ASSERT_TRUE(parsed.is_ok());
  rtk::json::Value result = aws::detail::unwrap_dynamodb_value(parsed.value(), 0);
  EXPECT_EQ(result, rtk::json::Value(123));

  // Test f64
  const std::string json2 = R"({"N": "123.45"})";
  rtk::Result<rtk::json::Value> parsed2 = rtk::json::from_str(json2);
  ASSERT_TRUE(parsed2.is_ok());
  rtk::json::Value result2 = aws::detail::unwrap_dynamodb_value(parsed2.value(), 0);
  EXPECT_TRUE(result2.is_number());
}

TEST(aws_cmd, test_dynamodb_ns_type_parsing) {
  // Test NS with integers and floats
  const std::string json = R"({"NS": ["123", "456", "78.9"]})";
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json);
  ASSERT_TRUE(parsed.is_ok());
  rtk::json::Value result = aws::detail::unwrap_dynamodb_value(parsed.value(), 0);
  const rtk::json::Value::array_t* arr = rtk::json::as_array(result);
  ASSERT_TRUE(arr != nullptr);
  EXPECT_EQ(arr->size(), 3u);
  EXPECT_EQ((*arr)[0], rtk::json::Value(123));
  EXPECT_EQ((*arr)[1], rtk::json::Value(456));
  EXPECT_TRUE((*arr)[2].is_number());
}

TEST(aws_cmd, test_filter_dynamodb_items_with_capacity) {
  const std::string json = R"({
            "Items": [
                {"id": {"N": "1"}, "name": {"S": "item1"}}
            ],
            "Count": 1,
            "ScannedCount": 1,
            "ConsumedCapacity": {
                "CapacityUnits": 2.5
            }
        })";
  auto result = aws::detail::filter_dynamodb_items(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "Count: 1/1"));
  EXPECT_TRUE(rtk::str::contains(result->text, "Capacity: 2.5 RCU"));
}

TEST(aws_cmd, test_filter_dynamodb_items_with_pagination) {
  const std::string json = R"({
            "Items": [
                {"id": {"N": "1"}, "name": {"S": "item1"}}
            ],
            "Count": 1,
            "ScannedCount": 1,
            "LastEvaluatedKey": {
                "id": {"N": "1"}
            }
        })";
  auto result = aws::detail::filter_dynamodb_items(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::contains(result->text, "Count: 1/1"));
  EXPECT_TRUE(rtk::str::contains(result->text, "(paginated — more results available)"));
}

// === Snapshot-style tests: verify full output format ===

TEST(aws_cmd, test_snapshot_logs_events_format) {
  const std::string json = R"({
            "events": [
                {"timestamp": 1705312200000, "message": "INFO: server started\n", "ingestionTime": 1705312201000},
                {"timestamp": 1705312260000, "message": "ERROR: connection lost\n", "ingestionTime": 1705312261000}
            ],
            "nextForwardToken": "f/token123"
        })";
  auto result = aws::detail::filter_logs_events(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text,
            "2024-01-15 09:50:00 INFO: server started\n2024-01-15 09:51:00 ERROR: connection lost");
}

TEST(aws_cmd, test_snapshot_lambda_list_format) {
  const std::string json = R"({"Functions": [
            {"FunctionName": "api", "Runtime": "python3.12", "MemorySize": 512, "Timeout": 30, "State": "Active"}
        ]})";
  auto result = aws::detail::filter_lambda_list(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "api python3.12 512MB 30s Active");
}

TEST(aws_cmd, test_snapshot_dynamodb_scan_format) {
  const std::string json =
      R"({"Items": [{"id": {"N": "1"}, "name": {"S": "Alice"}}], "Count": 1, "ScannedCount": 1})";
  auto result = aws::detail::filter_dynamodb_items(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "Count: 1/1\n{\"id\":1,\"name\":\"Alice\"}");
}

TEST(aws_cmd, test_snapshot_security_groups_format) {
  const std::string json = R"({"SecurityGroups": [{
            "GroupName": "web", "GroupId": "sg-1",
            "IpPermissions": [{"IpProtocol": "tcp", "FromPort": 443, "ToPort": 443, "IpRanges": [{"CidrIp": "0.0.0.0/0"}], "Ipv6Ranges": [], "UserIdGroupPairs": []}],
            "IpPermissionsEgress": [{"IpProtocol": "-1", "IpRanges": [{"CidrIp": "0.0.0.0/0"}], "Ipv6Ranges": [], "UserIdGroupPairs": []}]
        }]})";
  auto result = aws::detail::filter_security_groups(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "web (sg-1) ingress: tcp/443<-0.0.0.0/0 | egress: all<-0.0.0.0/0");
}

TEST(aws_cmd, test_snapshot_cfn_events_format) {
  const std::string json = R"({"StackEvents": [
            {"Timestamp": "2024-01-15T10:30:00Z", "LogicalResourceId": "Bucket", "ResourceType": "AWS::S3::Bucket", "ResourceStatus": "CREATE_FAILED", "ResourceStatusReason": "Already exists"},
            {"Timestamp": "2024-01-15T10:29:00Z", "LogicalResourceId": "VPC", "ResourceType": "AWS::EC2::VPC", "ResourceStatus": "CREATE_COMPLETE"}
        ]})";
  auto result = aws::detail::filter_cfn_events(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(rtk::str::starts_with(result->text,
                                    "CloudFormation: 2 events (1 failed, 1 successful)"));
  EXPECT_TRUE(rtk::str::contains(result->text, "--- FAILURES ---"));
  EXPECT_TRUE(rtk::str::contains(result->text, "Bucket S3::Bucket CREATE_FAILED REASON: Already exists"));
}

// === Empty collection edge cases ===

TEST(aws_cmd, test_filter_lambda_list_empty) {
  const std::string json = R"({"Functions": []})";
  auto result = aws::detail::filter_lambda_list(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "");
}

TEST(aws_cmd, test_filter_iam_roles_empty) {
  const std::string json = R"({"Roles": []})";
  auto result = aws::detail::filter_iam_roles(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "");
}

TEST(aws_cmd, test_filter_iam_users_empty) {
  const std::string json = R"({"Users": []})";
  auto result = aws::detail::filter_iam_users(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "");
}

TEST(aws_cmd, test_filter_dynamodb_items_empty) {
  const std::string json = R"({"Items": [], "Count": 0, "ScannedCount": 0})";
  auto result = aws::detail::filter_dynamodb_items(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "Count: 0/0");
}

TEST(aws_cmd, test_filter_ecs_tasks_empty) {
  const std::string json = R"({"tasks": []})";
  auto result = aws::detail::filter_ecs_tasks(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "");
}

TEST(aws_cmd, test_filter_security_groups_empty) {
  const std::string json = R"({"SecurityGroups": []})";
  auto result = aws::detail::filter_security_groups(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "");
}

TEST(aws_cmd, test_filter_s3_objects_empty) {
  const std::string json = R"({})";
  auto result = aws::detail::filter_s3_objects(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "");
}

TEST(aws_cmd, test_filter_sqs_messages_empty) {
  const std::string json = R"({})";
  auto result = aws::detail::filter_sqs_messages(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "");
}

TEST(aws_cmd, test_filter_logs_events_empty) {
  const std::string json = R"({"events": []})";
  auto result = aws::detail::filter_logs_events(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "");
}

TEST(aws_cmd, test_filter_ec2_instances_empty) {
  const std::string json = R"({"Reservations": []})";
  auto result = aws::detail::filter_ec2_instances(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "EC2: 0 instances");
}

TEST(aws_cmd, test_filter_cfn_events_empty) {
  const std::string json = R"({"StackEvents": []})";
  auto result = aws::detail::filter_cfn_events(json);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->text, "CloudFormation: 0 events (0 failed, 0 successful)");
}

TEST(aws_cmd, test_filter_cfn_events_failure_count_exceeds_max_items) {
  // Verify that failed_count reports the real count, not the capped collection size
  std::vector<std::string> events;
  for (int i = 0; i < 30; ++i) {
    events.push_back(fmt::format(
        R"({{"Timestamp": "2024-01-15T10:30:00Z", "LogicalResourceId": "Res{}", "ResourceType": "AWS::Lambda::Function", "ResourceStatus": "CREATE_FAILED", "ResourceStatusReason": "Error {}", "ResourceProperties": "{{}}"}})",
        i, i));
  }
  const std::string json = fmt::format(R"({{"StackEvents": [{}]}})", rtk::str::join(events, ","));
  auto result = aws::detail::filter_cfn_events(json);
  ASSERT_TRUE(result.has_value());
  // Should report all 30 failures, not capped at MAX_ITEMS (20)
  EXPECT_TRUE(rtk::str::contains(result->text, "30 failed"));
}

// Regression: generic AWS path (unsupported subcommand returning JSON) must
// compress responses while preserving values, not collapse them to schema
// type names. Calls the primitive used at aws_cmd.rs run_generic line 259.
TEST(aws_cmd, test_aws_unsupported_subcommand_json_preserves_values) {
  const std::string fixture =
      rtk::test::fixture("tests/fixtures/aws_backup_describe_global_settings.json");
  rtk::Result<std::string> output =
      rtk::cmds::system::json_cmd::filter_json_compact(fixture, aws::JSON_COMPRESS_DEPTH);
  ASSERT_TRUE(output.is_ok()) << "filter_json_compact must not error on valid AWS JSON";

  EXPECT_TRUE(rtk::str::contains(output.value(), "\"false\""))
      << "values must be preserved (expected literal \"false\"), got:\n" << output.value();
  EXPECT_FALSE(rtk::str::contains(output.value(), ": string"))
      << "schema-type leakage detected (\": string\" found), got:\n" << output.value();
  EXPECT_TRUE(rtk::str::contains(output.value(), "isMpaEnabled"))
      << "object keys must be preserved, got:\n" << output.value();
}
