CREATE TABLE "account_profile" (
	"user_id" text NOT NULL,
	"profile_sync_id" uuid NOT NULL,
	"name" text NOT NULL,
	"avatar_index" integer DEFAULT 0 NOT NULL,
	"updated_at" timestamp with time zone DEFAULT now() NOT NULL,
	"deleted" boolean DEFAULT false NOT NULL,
	CONSTRAINT "account_profile_user_id_profile_sync_id_pk" PRIMARY KEY("user_id","profile_sync_id")
);
--> statement-breakpoint
ALTER TABLE "account_profile" ADD CONSTRAINT "account_profile_user_id_user_id_fk" FOREIGN KEY ("user_id") REFERENCES "public"."user"("id") ON DELETE cascade ON UPDATE no action;